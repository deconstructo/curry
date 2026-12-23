# Module: (curry neo4j)

*v1.2.2 — 2026-06-07*

Neo4j graph database client using the Bolt 4.x/5.x wire protocol directly.
Pure POSIX sockets with PackStream binary encoding, modelled on the Redis
module — including its optional-OpenSSL TLS pattern (`neo4j-connect-tls`,
below).

Bolt version is negotiated automatically: the module proposes 5.4, 5.0, and the
full 4.0–4.4 range; Neo4j picks the highest mutually-supported version. Bolt 5.1+
authentication (split HELLO / LOGON) is handled transparently.

## Installation

No extra packages required beyond a running Neo4j instance.

```bash
# Docker (quickest)
docker run --publish=7474:7474 --publish=7687:7687 \
  --env NEO4J_AUTH=neo4j/yourpassword neo4j:latest

# Neo4j Desktop — download from https://neo4j.com/download/
# or Homebrew (macOS)
brew install neo4j
neo4j start
```

Enable the module at build time:

```bash
cmake -B build -DBUILD_MODULE_NEO4J=ON
cmake --build build
```

## Import

```scheme
(import (curry neo4j))
```

## Connection

```scheme
(neo4j-connect host port)               ; → conn  (anonymous / no auth)
(neo4j-connect host port user password) ; → conn  (basic authentication)
(neo4j-disconnect conn)                 ; → void
```

The default Neo4j Bolt port is **7687**.

```scheme
; Anonymous (Neo4j configured with NEO4J_AUTH=none)
(define db (neo4j-connect "localhost" 7687))

; Authenticated
(define db (neo4j-connect "localhost" 7687 "neo4j" "yourpassword"))

(neo4j-disconnect db)
```

`neo4j-connect` sends credentials in cleartext — fine on `localhost` or a
network you already trust, but not across an untrusted network. When built
with OpenSSL present (the default; check the CMake configure log for
"Neo4j TLS support enabled"), `neo4j-connect-tls` wraps the socket in a TLS
session (`bolt+s`/`neo4j+s`-style, verifying the server certificate by
default) before a single Bolt byte — including the HELLO/LOGON credentials —
goes over the wire:

```scheme
(neo4j-connect-tls host port)                  ; → conn  (anonymous)
(neo4j-connect-tls host port user password)    ; → conn  (basic auth over TLS)
(neo4j-connect-tls host port user password ca) ; → conn  (custom CA cert file)
```

`neo4j-disconnect` works the same for both — it detects and cleans up the
TLS session automatically.

## Queries

```scheme
(neo4j-run conn cypher)              ; → list of row alists
(neo4j-run conn cypher params-alist) ; → list of row alists, with parameters
```

Each result row is an alist of `(column-name . value)` pairs. Column names are
interned as symbols. An empty result set returns `'()`.

```scheme
; Simple query
(neo4j-run db "RETURN 1 AS n, 'hello' AS s")
; => (((n . 1) (s . "hello")))

; All nodes of a label
(neo4j-run db "MATCH (p:Person) RETURN p.name AS name, p.age AS age")
; => (((name . "Alice") (age . 30))
;     ((name . "Bob")   (age . 25)) ...)
```

### Parameters

Pass query parameters as an alist of `(symbol . value)` or `(string . value)` pairs.
Cypher refers to them as `$name`.

```scheme
(neo4j-run db
  "MATCH (p:Person) WHERE p.name = $name RETURN p"
  '((name . "Alice")))
; => (((p . ((id . 0) (labels . ("Person")) (properties . ((name . "Alice") (age . 30)))))))
```

Parameters avoid string interpolation and SQL/Cypher injection.

## Transactions

```scheme
(neo4j-begin-tx conn)   ; → tx
(neo4j-commit   tx)     ; → void
(neo4j-rollback tx)     ; → void
```

A transaction handle `tx` is used exactly like a connection handle with
`neo4j-run`. Multiple queries within a transaction see each other's writes and
are committed atomically.

```scheme
(define tx (neo4j-begin-tx db))

(neo4j-run tx "CREATE (a:Account {id: $id, balance: $bal})"
              '((id . 1) (bal . 1000)))
(neo4j-run tx "CREATE (a:Account {id: $id, balance: $bal})"
              '((id . 2) (bal . 500)))
(neo4j-run tx
  "MATCH (a:Account {id:1}), (b:Account {id:2})
   CREATE (a)-[:TRANSFER {amount: 200}]->(b)"
  '())

(neo4j-commit tx)
```

If an error occurs, roll back:

```scheme
(define tx (neo4j-begin-tx db))
(guard (exn (#t (neo4j-rollback tx) (raise exn)))
  (neo4j-run tx "MERGE (n:Node {id: $id}) SET n.val = $val"
                '((id . 42) (val . 99)))
  (neo4j-commit tx))
```

An error from the server ends the transaction, and undoes its changes, at once. After
that `neo4j-run` and `neo4j-commit` with `tx` raise an error, and `neo4j-rollback`
returns without doing anything. The same applies when a reply cannot be decoded. An
error in the parameters, which is found before anything is sent, leaves the transaction
open. Once a transaction is committed or rolled back, using `tx` again raises an error.
Only one transaction can be open on a connection.

Use `tx`, not the connection, for every query of a transaction. A query with the
connection's own handle runs in the open transaction too, but if an error has ended the
transaction it runs, and is committed, on its own.

## Errors and limits

After an error from the server the connection can be used again. If the connection was
cut off part-way through a message, every later call raises "an earlier error left this
connection unusable": disconnect, and connect again.

A query with its parameters, and each message from the server (one row of the result),
can be at most 256 MB. Values in a reply can be nested at most 1000 deep. The decoded
values need more memory than the message, and the number of rows has no limit, so connect
only to servers that you trust.

With `neo4j-connect-tls` on Linux, writing to a server that has closed the connection can
end the program (SIGPIPE).

## Type mapping

PackStream values returned by Neo4j are decoded to Scheme values as follows:

| PackStream type | Scheme value |
|----------------|--------------|
| Null | `'()` |
| Boolean | `#t` / `#f` |
| Integer | exact integer |
| Float | flonum |
| String | string |
| Bytes | bytevector |
| List | proper list |
| Map | alist `((key . val) ...)` — keys are strings |
| Node | alist `((id . N) (labels . (str ...)) (properties . alist))` |
| Relationship | alist `((id . N) (type . str) (start . N) (end . N) (properties . alist))` |
| Path | `(path nodes rels sequence)` — raw decoded fields |

For query parameters (Scheme → PackStream), alists are encoded as maps,
proper lists as arrays, booleans, exact integers (of at most 64 bits), flonums, strings, and symbols
are each encoded to their PackStream equivalents. Symbols are encoded as
strings. `'()` encodes as Null. A list counts as an alist, and so becomes a
map, only when every element is a pair whose car is a symbol or a string, since
those are the only keys a map can have: `((1 2) (3 4))` is a list of two lists.

A parameter list or alist that is not a proper list (a dotted pair such as
`(1 . 2)` as a value, or a circular list) raises an error, as does a value
nested more than 256 lists deep. Before #892 a dotted pair was encoded as
the elements before the dot, and a circular list hung.

## Examples

### Populate and query a social graph

```scheme
(import (curry neo4j))

(define db (neo4j-connect "localhost" 7687 "neo4j" "test"))

; Create nodes and relationships
(define setup (neo4j-begin-tx db))
(neo4j-run setup
  "CREATE (a:Person {name:'Alice', age:30}),
          (b:Person {name:'Bob',   age:25}),
          (c:Person {name:'Carol', age:28}),
          (a)-[:KNOWS]->(b),
          (b)-[:KNOWS]->(c)" '())
(neo4j-commit setup)

; Query: friends of Alice
(neo4j-run db
  "MATCH (a:Person {name:'Alice'})-[:KNOWS]->(f) RETURN f.name AS name")
; => (((name . "Bob")))

; Query: mutual acquaintances within 2 hops
(neo4j-run db
  "MATCH (a:Person {name:'Alice'})-[:KNOWS*1..2]->(x) RETURN DISTINCT x.name AS name")
; => (((name . "Bob")) ((name . "Carol")))

(neo4j-disconnect db)
```

### Parameterized upsert

```scheme
(import (curry neo4j))

(define db (neo4j-connect "localhost" 7687 "neo4j" "test"))

(define (upsert-person! name age)
  (neo4j-run db
    "MERGE (p:Person {name: $name}) SET p.age = $age RETURN p.name AS name"
    (list (cons 'name name) (cons 'age age))))

(upsert-person! "Dave" 35)
(upsert-person! "Eve"  29)
```

### Using actors for concurrent access

Each actor owns one connection — connections are not thread-safe.

```scheme
(import (curry neo4j))

(define (make-neo4j-actor host port user pass)
  (spawn (lambda ()
    (define db (neo4j-connect host port user pass))
    (let loop ()
      (let ((msg (receive)))
        (cond
          ((and (pair? msg) (eq? (car msg) 'query))
           (let ((reply-to (cadr msg))
                 (cypher   (caddr msg))
                 (params   (cdddr msg)))
             (send! reply-to
               (guard (e (#t (cons 'error (condition/report-string e))))
                 (cons 'ok (neo4j-run db cypher
                             (if (null? params) '() (car params))))))))
          ((eq? msg 'quit)
           (neo4j-disconnect db)
           #f))
        (when (not (eq? msg 'quit)) (loop)))))))

(define gdb (make-neo4j-actor "localhost" 7687 "neo4j" "test"))

; Send a query and wait for the result
(send! gdb (list 'query (self) "MATCH (n:Person) RETURN count(n) AS total"))
(let ((result (receive)))
  (display (cdr (assq 'total (caadr result)))) (newline))

(send! gdb 'quit)
```

## Notes

- The connection is **not thread-safe**. Use one connection (or actor) per thread.
- Both `conn` and `tx` handles are opaque objects; do not share between threads.
- Large result sets are fully buffered in memory. For streaming, issue multiple
  queries with `SKIP`/`LIMIT`.
- `neo4j-disconnect` sends a Bolt `GOODBYE` message before closing the socket.
  Always disconnect explicitly; do not rely on GC to close connections.
- Bolt protocol errors (authentication failure, bad Cypher, constraint violations)
  raise Scheme errors via `curry-error`; catch them with `guard`.
- Tested against Neo4j 4.4 and 5.x Community and Enterprise editions.
