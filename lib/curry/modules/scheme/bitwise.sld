;; (scheme bitwise): R7RS-large, Tangerine edition, which adopted SRFI 151.
;; The library is (srfi s151 bitwise).
(define-library (scheme bitwise)
  (import (srfi s151 bitwise))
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
    banû-nāgir-ṣibtim 𒌋𒂍𒌋𒁹𒁹))
