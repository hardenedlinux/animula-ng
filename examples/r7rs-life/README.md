# R7RS-small 5.6.2 Game of Life

Conway's Game of Life from R7RS-small Section 5.6.2 (`(example grid)`,
`(example life)`, `main.scm`), compiled with `laco` to a 1.8 KB `.lef` bytecode
image (`main.lef`).

Each generation is buffered through an R7RS string port
(`open-output-string` / `get-output-string`) and redrawn in place with relative
ANSI cursor-up (`ESC[19A\r`), keeping the REPL prompt and `(info)` output
visible above the board.

## Run on Linux Host

```bash
./build/linux/animula-vm examples/r7rs-life/main.lef
```

## Recompile with `laco`

```bash
laco -L examples/r7rs-life -o examples/r7rs-life/main.lef examples/r7rs-life/main.scm
```

## Run Live on Alonzo (STM32F411) via BLE REPL

Start the wireless BLE REPL:

```bash
LACO_LIBRARY_PATH=examples/r7rs-life ./build/animula-cli --ble --addr <MAC> repl
```

Run the precompiled 1.8 KB `.lef` bytecode:

```scheme
(info)
(run-ram "examples/r7rs-life/main.lef")
```

Or type R7RS-small code directly in the REPL:

```scheme
(import (scheme base)
        (only (example life) life)
        (rename (prefix (example grid) grid-) (grid-make make-grid)))

(define grid
  (let ((g (make-grid 16 24)))
    (grid-set! g 1 2 #t)
    (grid-set! g 2 3 #t)
    (grid-set! g 3 1 #t)
    (grid-set! g 3 2 #t)
    (grid-set! g 3 3 #t)
    (grid-set! g 10 17 #t)
    (grid-set! g 10 18 #t)
    (grid-set! g 10 19 #t)
    g))

(life grid 50)
```
