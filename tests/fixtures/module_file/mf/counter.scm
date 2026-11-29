;; A module file without define-library: runs in a child of the global
;; environment. More than eight definitions, so the frame grows after the
;; first closure has cached the slot of `n`.
(define n 0)
(define (inc!) (set! n (+ n 1)) n)
(define (get) n)
(inc!)
(define d1 1) (define d2 2) (define d3 3) (define d4 4) (define d5 5)
(define d6 6) (define d7 7) (define d8 8) (define d9 9) (define d10 10)
(define d11 11) (define d12 12) (define d13 13) (define d14 14) (define d15 15)
(define d16 16) (define d17 17) (define d18 18) (define d19 19) (define d20 20)
(set! n 100)
(define (sum-d) (+ d1 d2 d3 d4 d5 d6 d7 d8 d9 d10 d11 d12 d13 d14 d15 d16 d17 d18 d19 d20))
;; shadows the global `list-length-or-zero`-style name: a module definition
;; of a core name must not change the core binding for other code
(define (iota . args) 'module-iota)
