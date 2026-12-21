;;; SRFI 151: Bitwise Operations. R7RS-large adopted it as (scheme bitwise)
;;; in the Tangerine edition. The public names are (srfi 151),
;;; (srfi srfi-151) and (scheme bitwise); all three re-export this library.
;;;
;;; Built on the core, which has bitwise-not, -and, -ior, -xor,
;;; arithmetic-shift, bit-count and integer-length (src/builtins_r7rs.c) and
;;; the R6RS (rnrs arithmetic bitwise) names (src/builtins_r6rs.c; the bit
;;; arithmetic is in src/numeric.c, on GMP). Where SRFI 151 and R6RS describe
;;; the same procedure, this library binds the SRFI name to the R6RS one, so
;;; procedure-name and error messages give the R6RS name:
;;;   first-set-bit     = bitwise-first-bit-set
;;;   bit-field         = bitwise-bit-field
;;;   bit-field-reverse = bitwise-reverse-bit-field
;;;   bitwise-if        (the same name in both)
;;; Where they differ, the SRFI procedure is written here:
;;;   bit-set?, copy-bit: the index comes first (R6RS: the integer first);
;;;   bit-field-replace: (dest source start end) (R6RS: (to start end from));
;;;   bit-field-rotate: (i count start end), and count may be negative
;;;     (R6RS: (i start end count), count non-negative);
;;;   bit-count is in the core; it differs from R6RS bitwise-bit-count for a
;;;     negative number (the count of 0 bits, not its bitwise-not).
;;;
;;; "It is an error" cases: list->bits and vector->bits read any true value
;;; as a 1 bit; bits->list and bits->vector of a negative i give its low len
;;; bits (len must then be given: integer-length counts the bits below the
;;; infinite run of 1s).

(define-library (srfi s151 bitwise)
  (import (scheme base))
  (import (curry private lang-aliases))
  (export
    bitwise-not bitwise-and bitwise-ior bitwise-xor bitwise-eqv
    bitwise-nand bitwise-nor bitwise-andc1 bitwise-andc2
    bitwise-orc1 bitwise-orc2
    arithmetic-shift bit-count integer-length bitwise-if
    bit-set? copy-bit bit-swap any-bit-set? every-bit-set? first-set-bit
    bit-field bit-field-any? bit-field-every? bit-field-clear bit-field-set
    bit-field-replace bit-field-replace-same bit-field-rotate bit-field-reverse
    bits->list list->bits bits->vector vector->bits bits
    bitwise-fold bitwise-for-each bitwise-unfold make-bitwise-generator
    ;; Akkadian synonyms, defined at the end of this file
    mitḫur-ṣibtim 𒈷𒈷𒁹𒁹
    lā-kilallān-ṣibtim 𒉡𒌋𒁹𒁹
    lā-ištēn-ṣibtim 𒉡𒀸𒁹𒁹𒁹
    kilallān-ṣibtim-nakri-pānîm 𒌋𒁹𒁹𒉡𒊕
    kilallān-ṣibtim-nakri-warkîm 𒌋𒁹𒁹𒉡𒆜
    ištēn-ṣibtim-nakri-pānîm 𒀸𒁹𒁹𒁹𒉡𒊕
    ištēn-ṣibtim-nakri-warkîm 𒀸𒁹𒁹𒁹𒉡𒆜
    amār-ṣibtim? 𒅆𒁹𒁹?
    šakān-ṣibtim 𒋻𒁹𒁹
    šupēl-ṣibtim 𒅆𒍪𒁹𒁹
    ibašši-ištēn-ṣibtim? 𒋻𒅁𒂗𒁹𒁹?
    gabbu-ṣibtim? 𒈷𒀸𒁹𒁹?
    ibašši-ištēn-eqlim? 𒋻𒅁𒂗𒆠𒁹𒁹?
    gabbu-eqlim? 𒈷𒀸𒆠𒁹𒁹?
    nasāḫ-eqlim 𒌑𒈧𒆠𒁹𒁹
    malû-eqlim 𒃲𒆠𒁹𒁹
    šakān-eqlim 𒋻𒆠𒁹𒁹
    šakān-eqlim-kīma 𒋻𒆠𒁹𒁹𒍪
    saḫār-eqlim 𒄀𒆠𒁹𒁹
    ṣibtum-ana-nindabî 𒁹𒁹𒄿𒌝
    nindabûm-ana-ṣibtim 𒄿𒌝𒁹𒁹
    ṣibtum-ana-ṣindim 𒁹𒁹𒀸𒌋
    ṣindānum-ana-ṣibtim 𒀸𒌋𒁹𒁹
    ṣibātum 𒇽𒁹𒁹
    lapāt-ṣibtim 𒄀𒃲𒁹𒁹
    ana-kālāma-ṣibtim 𒀀𒈾𒆠𒁹𒁹
    patār-ṣibtim 𒁀𒂗𒁹𒁹
    banû-nāgir-ṣibtim 𒌋𒂍𒌋𒁹𒁹)
  (begin

    ;; ---- Basic operations ----

    ;; Associative, identity -1: (bitwise-eqv a b c) = (bitwise-eqv (bitwise-eqv a b) c).
    (define (bitwise-eqv . is)
      (let loop ((is is) (r -1))
        (if (null? is)
            r
            (loop (cdr is) (bitwise-not (bitwise-xor r (car is)))))))

    (define (bitwise-nand i j) (bitwise-not (bitwise-and i j)))
    (define (bitwise-nor i j) (bitwise-not (bitwise-ior i j)))
    (define (bitwise-andc1 i j) (bitwise-and (bitwise-not i) j))
    (define (bitwise-andc2 i j) (bitwise-and i (bitwise-not j)))
    (define (bitwise-orc1 i j) (bitwise-ior (bitwise-not i) j))
    (define (bitwise-orc2 i j) (bitwise-ior i (bitwise-not j)))

    ;; ---- Single-bit operations ----

    (define (bit-set? index i) (bitwise-bit-set? i index))

    (define (copy-bit index i bool) (bitwise-copy-bit i index (if bool 1 0)))

    (define (bit-swap index1 index2 i)
      (let ((b1 (bitwise-bit-set? i index1))
            (b2 (bitwise-bit-set? i index2)))
        (if (eq? b1 b2)
            i
            (bitwise-copy-bit (bitwise-copy-bit i index1 (if b2 1 0))
                              index2 (if b1 1 0)))))

    (define (any-bit-set? test-bits i) (not (zero? (bitwise-and test-bits i))))
    (define (every-bit-set? test-bits i) (= test-bits (bitwise-and test-bits i)))

    (define first-set-bit bitwise-first-bit-set)

    ;; ---- Bit fields ----

    (define bit-field bitwise-bit-field)

    (define (bit-field-any? i start end)
      (not (zero? (bitwise-bit-field i start end))))

    ;; Every bit of the field is 1 when no bit of the complement's field is.
    (define (bit-field-every? i start end)
      (zero? (bitwise-bit-field (bitwise-not i) start end)))

    (define (bit-field-clear i start end) (bitwise-copy-bit-field i start end 0))
    (define (bit-field-set i start end) (bitwise-copy-bit-field i start end -1))

    (define (bit-field-replace dest source start end)
      (bitwise-copy-bit-field dest start end source))

    (define (bit-field-replace-same dest source start end)
      (bitwise-copy-bit-field dest start end (bitwise-bit-field source start end)))

    ;; A negative count rotates towards bit 0. R6RS takes only a count >= 0, so
    ;; the count is reduced modulo the width here. A field of width 0 or less is
    ;; passed on with count 0, for bitwise-rotate-bit-field to accept or refuse.
    (define (bit-field-rotate i count start end)
      (let ((width (- end start)))
        (bitwise-rotate-bit-field i start end
                                  (if (positive? width) (modulo count width) 0))))

    (define bit-field-reverse bitwise-reverse-bit-field)

    ;; ---- Bits conversion ----

    (define (bits->list i . len)
      (let loop ((k (- (if (pair? len) (car len) (integer-length i)) 1))
                 (acc '()))
        (if (< k 0)
            acc
            (loop (- k 1) (cons (bitwise-bit-set? i k) acc)))))

    (define (bits->vector i . len)
      (list->vector (apply bits->list i len)))

    ;; Highest bit first, so each step is one shift and one ior.
    (define (list->bits bools)
      (let loop ((l (reverse bools)) (r 0))
        (if (null? l)
            r
            (loop (cdr l) (bitwise-ior (arithmetic-shift r 1) (if (car l) 1 0))))))

    (define (vector->bits v) (list->bits (vector->list v)))

    (define (bits . bools) (list->bits bools))

    ;; ---- Fold, unfold and generate ----

    (define (bitwise-fold proc seed i)
      (let ((len (integer-length i)))
        (let loop ((k 0) (r seed))
          (if (= k len)
              r
              (loop (+ k 1) (proc (bitwise-bit-set? i k) r))))))

    (define (bitwise-for-each proc i)
      (let ((len (integer-length i)))
        (let loop ((k 0))
          (if (< k len)
              (begin (proc (bitwise-bit-set? i k))
                     (loop (+ k 1)))))))

    (define (bitwise-unfold stop? mapper successor seed)
      (let loop ((state seed) (k 0) (r 0))
        (if (stop? state)
            r
            (loop (successor state)
                  (+ k 1)
                  (if (mapper state) (bitwise-ior r (arithmetic-shift 1 k)) r)))))

    ;; An infinite SRFI 121/158 generator of the bits of i, bit 0 first.
    (define (make-bitwise-generator i)
      (let ((k 0))
        (lambda ()
          (let ((b (bitwise-bit-set? i k)))
            (set! k (+ k 1))
            b))))

    ;; ---- Akkadian synonyms: lib/curry/modules/curry/private/lang-aliases.scm ----
    ;; The words follow the core bitwise names in src/akkadian_names.h:
    ;; ṣibtum (bit), eqlum (field). The SRFI names bound to an R6RS procedure
    ;; above (first-set-bit, bit-field, bit-field-reverse) share its words,
    ;; which are in the core.
    (define-name-aliases
      (bitwise-eqv             mitḫur-ṣibtim                 𒈷𒈷𒁹𒁹)
      (bitwise-nand            lā-kilallān-ṣibtim            𒉡𒌋𒁹𒁹)
      (bitwise-nor             lā-ištēn-ṣibtim               𒉡𒀸𒁹𒁹𒁹)
      (bitwise-andc1           kilallān-ṣibtim-nakri-pānîm   𒌋𒁹𒁹𒉡𒊕)
      (bitwise-andc2           kilallān-ṣibtim-nakri-warkîm  𒌋𒁹𒁹𒉡𒆜)
      (bitwise-orc1            ištēn-ṣibtim-nakri-pānîm      𒀸𒁹𒁹𒁹𒉡𒊕)
      (bitwise-orc2            ištēn-ṣibtim-nakri-warkîm     𒀸𒁹𒁹𒁹𒉡𒆜)
      (bit-set?                amār-ṣibtim?                  𒅆𒁹𒁹?)
      (copy-bit                šakān-ṣibtim                  𒋻𒁹𒁹)
      (bit-swap                šupēl-ṣibtim                  𒅆𒍪𒁹𒁹)
      (any-bit-set?            ibašši-ištēn-ṣibtim?          𒋻𒅁𒂗𒁹𒁹?)
      (every-bit-set?          gabbu-ṣibtim?                 𒈷𒀸𒁹𒁹?)
      (bit-field-any?          ibašši-ištēn-eqlim?           𒋻𒅁𒂗𒆠𒁹𒁹?)
      (bit-field-every?        gabbu-eqlim?                  𒈷𒀸𒆠𒁹𒁹?)
      (bit-field-clear         nasāḫ-eqlim                   𒌑𒈧𒆠𒁹𒁹)
      (bit-field-set           malû-eqlim                    𒃲𒆠𒁹𒁹)
      (bit-field-replace       šakān-eqlim                   𒋻𒆠𒁹𒁹)
      (bit-field-replace-same  šakān-eqlim-kīma              𒋻𒆠𒁹𒁹𒍪)
      (bit-field-rotate        saḫār-eqlim                   𒄀𒆠𒁹𒁹)
      (bits->list              ṣibtum-ana-nindabî            𒁹𒁹𒄿𒌝)
      (list->bits              nindabûm-ana-ṣibtim           𒄿𒌝𒁹𒁹)
      (bits->vector            ṣibtum-ana-ṣindim             𒁹𒁹𒀸𒌋)
      (vector->bits            ṣindānum-ana-ṣibtim           𒀸𒌋𒁹𒁹)
      (bits                    ṣibātum                       𒇽𒁹𒁹)
      (bitwise-fold            lapāt-ṣibtim                  𒄀𒃲𒁹𒁹)
      (bitwise-for-each        ana-kālāma-ṣibtim             𒀀𒈾𒆠𒁹𒁹)
      (bitwise-unfold          patār-ṣibtim                  𒁀𒂗𒁹𒁹)
      (make-bitwise-generator  banû-nāgir-ṣibtim             𒌋𒂍𒌋𒁹𒁹))))
