/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026-2027
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/* Generated from spec/isa-spec.scm by tools/gen-prim-table.scm.
 * Do not edit by hand. */
#ifndef ANIMULA_PRIM_TABLE_H
#define ANIMULA_PRIM_TABLE_H

#define AN_PRIM_COUNT 297u
#define AN_HELPER_BASE 128u
#define AN_HELPER_ABI 2u
#define AN_HCAT_COUNT 3u
#define AN_HCAT_ID_LEARN 1u
#define AN_HCAT_LEARN (1u << 0u)
#define AN_HCAT_ID_MODEL 2u
#define AN_HCAT_MODEL (1u << 1u)
#define AN_HCAT_ID_EVENT 3u
#define AN_HCAT_EVENT (1u << 2u)
#define AN_HCAT_ALL 0x7u

/* bit 0: accepted in the full tier, bit 1: in the kernel tier */
static const uint8_t an_prim_tier[AN_PRIM_COUNT] = {
  3, /* 0 return */
  3, /* 1 pop */
  3, /* 2 + */
  3, /* 3 - */
  3, /* 4 * */
  3, /* 5 / */
  1, /* 6 display */
  1, /* 7 apply */
  3, /* 8 not */
  3, /* 9 = */
  3, /* 10 < */
  3, /* 11 > */
  3, /* 12 <= */
  3, /* 13 >= */
  3, /* 14 restore */
  0, /* 15 reserved-1 */
  3, /* 16 modulo */
  3, /* 17 remainder */
  1, /* 18 for-each */
  1, /* 19 map */
  3, /* 20 list-ref */
  3, /* 21 list-set! */
  3, /* 22 append */
  3, /* 23 eqv? */
  3, /* 24 eq? */
  3, /* 25 equal? */
  1, /* 26 usleep */
  1, /* 27 device-configure! */
  1, /* 28 gpio-set! */
  1, /* 29 gpio-toggle! */
  1, /* 30 get-board-id */
  3, /* 31 cons */
  3, /* 32 car */
  3, /* 33 cdr */
  1, /* 34 read-char */
  1, /* 35 read-string */
  1, /* 36 read-line */
  3, /* 37 list->string */
  1, /* 38 i2c-read-byte! */
  1, /* 39 i2c-write-byte! */
  3, /* 40 null? */
  3, /* 41 pair? */
  1, /* 42 spi-transceive! */
  1, /* 43 i2c-read-list! */
  1, /* 44 i2c-write-list! */
  1, /* 45 with-exception-handler */
  3, /* 46 raise */
  1, /* 47 raise-continuable */
  3, /* 48 %error */
  3, /* 49 error-object? */
  3, /* 50 error-object-message */
  3, /* 51 error-object-irritants */
  3, /* 52 read-error? */
  3, /* 53 file-error? */
  1, /* 54 dynamic-wind */
  3, /* 55 list? */
  3, /* 56 string? */
  3, /* 57 char? */
  3, /* 58 keyword? */
  3, /* 59 symbol? */
  3, /* 60 procedure? */
  3, /* 61 primitive? */
  3, /* 62 boolean? */
  3, /* 63 number? */
  3, /* 64 integer? */
  3, /* 65 real? */
  3, /* 66 rational? */
  3, /* 67 complex? */
  3, /* 68 exact? */
  3, /* 69 inexact? */
  1, /* 70 i2c-read-bytevector! */
  3, /* 71 bytevector? */
  3, /* 72 %make-bytevector */
  3, /* 73 bytevector-length */
  3, /* 74 bytevector-u8-ref */
  3, /* 75 bytevector-u8-set! */
  3, /* 76 %bytevector-copy */
  3, /* 77 %bytevector-copy! */
  3, /* 78 bytevector-append */
  1, /* 79 i2c-write-bytevector! */
  3, /* 80 floor */
  3, /* 81 floor/ */
  3, /* 82 ceiling */
  3, /* 83 truncate */
  3, /* 84 round */
  1, /* 85 rationalize */
  3, /* 86 floor-quotient */
  3, /* 87 floor-remainder */
  3, /* 88 truncate/ */
  3, /* 89 truncate-quotient */
  3, /* 90 truncate-remainder */
  3, /* 91 numerator */
  3, /* 92 denominator */
  3, /* 93 exact-integer? */
  3, /* 94 finite? */
  3, /* 95 infinite? */
  3, /* 96 nan? */
  3, /* 97 zero? */
  3, /* 98 positive? */
  3, /* 99 negative? */
  3, /* 100 odd? */
  3, /* 101 even? */
  3, /* 102 square */
  1, /* 103 sqrt */
  3, /* 104 exact-integer-sqrt */
  3, /* 105 expt */
  1, /* 106 gpio-get */
  1, /* 107 vm-reset! */
  3, /* 108 %make-string */
  3, /* 109 string */
  3, /* 110 string-length */
  3, /* 111 string-ref */
  3, /* 112 string-set! */
  3, /* 113 string=? */
  3, /* 114 substring */
  3, /* 115 %string-append */
  3, /* 116 %string-copy */
  3, /* 117 %string-copy! */
  3, /* 118 %string-fill! */
  0, /* 119 fill-rect! */
  0, /* 120 wait-frame */
  0, /* 121 key-down? */
  0, /* 122 reserved */
  0, /* 123 reserved */
  0, /* 124 reserved */
  0, /* 125 reserved */
  0, /* 126 reserved */
  0, /* 127 reserved */
  3, /* 128 %learn-ref */
  3, /* 129 learn-ewma-update! */
  3, /* 130 learn-ewma-zscore */
  3, /* 131 learn-ewma-mean */
  3, /* 132 learn-cms-add! */
  3, /* 133 learn-cms-query */
  3, /* 134 learn-cms-freq */
  3, /* 135 learn-cms-decay! */
  3, /* 136 learn-hist-add! */
  3, /* 137 learn-hist-quantile */
  3, /* 138 learn-hist-decay! */
  3, /* 139 learn-lin-score */
  3, /* 140 learn-lin-update! */
  3, /* 141 learn-state-hash */
  3, /* 142 learn-snapshot! */
  3, /* 143 learn-restore! */
  3, /* 144 learn-reference-hash */
  3, /* 145 model-loaded? */
  3, /* 146 model-cost */
  3, /* 147 model-hash */
  3, /* 148 model-choose */
  3, /* 149 model-choose-ids */
  3, /* 150 event-input */
  3, /* 151 event-input-text */
  0, /* 152 reserved */
  0, /* 153 reserved */
  0, /* 154 reserved */
  0, /* 155 reserved */
  0, /* 156 reserved */
  0, /* 157 reserved */
  0, /* 158 reserved */
  0, /* 159 reserved */
  0, /* 160 reserved */
  0, /* 161 reserved */
  0, /* 162 reserved */
  0, /* 163 reserved */
  0, /* 164 reserved */
  0, /* 165 reserved */
  0, /* 166 reserved */
  0, /* 167 reserved */
  0, /* 168 reserved */
  0, /* 169 reserved */
  0, /* 170 reserved */
  0, /* 171 reserved */
  0, /* 172 reserved */
  0, /* 173 reserved */
  0, /* 174 reserved */
  0, /* 175 reserved */
  0, /* 176 reserved */
  0, /* 177 reserved */
  0, /* 178 reserved */
  0, /* 179 reserved */
  0, /* 180 reserved */
  0, /* 181 reserved */
  0, /* 182 reserved */
  0, /* 183 reserved */
  0, /* 184 reserved */
  0, /* 185 reserved */
  0, /* 186 reserved */
  0, /* 187 reserved */
  0, /* 188 reserved */
  0, /* 189 reserved */
  0, /* 190 reserved */
  0, /* 191 reserved */
  3, /* 192 set-car! */
  3, /* 193 set-cdr! */
  3, /* 194 make-vector */
  3, /* 195 vector-ref */
  3, /* 196 vector-set! */
  3, /* 197 vector-length */
  3, /* 198 vector? */
  3, /* 199 %values */
  1, /* 200 call-with-values */
  1, /* 201 %guard */
  3, /* 202 exact */
  1, /* 203 inexact */
  3, /* 204 char->integer */
  3, /* 205 integer->char */
  1, /* 206 actor-spawn */
  1, /* 207 actor-self */
  1, /* 208 actor-send! */
  1, /* 209 actor-recv! */
  1, /* 210 actor-yield! */
  1, /* 211 actor-watch-irq! */
  1, /* 212 %file-open */
  1, /* 213 %file-close */
  1, /* 214 %file-read */
  1, /* 215 %file-write */
  1, /* 216 file-exists? */
  1, /* 217 delete-file */
  1, /* 218 sock-connect */
  1, /* 219 sock-listen */
  1, /* 220 sock-accept */
  1, /* 221 sock-recv */
  1, /* 222 sock-send */
  1, /* 223 sock-close */
  1, /* 224 pwm-set! */
  1, /* 225 adc-read */
  1, /* 226 uart-write! */
  1, /* 227 uart-read */
  1, /* 228 wdt-init! */
  1, /* 229 wdt-feed! */
  1, /* 230 wifi-connect! */
  1, /* 231 wifi-disconnect! */
  1, /* 232 wifi-status */
  1, /* 233 link-send! */
  1, /* 234 link-recv */
  1, /* 235 sock-connect-tls */
  1, /* 236 eof-object */
  1, /* 237 eof-object? */
  1, /* 238 port? */
  1, /* 239 input-port? */
  1, /* 240 output-port? */
  1, /* 241 textual-port? */
  1, /* 242 binary-port? */
  1, /* 243 input-port-open? */
  1, /* 244 output-port-open? */
  1, /* 245 current-input-port */
  1, /* 246 current-output-port */
  1, /* 247 current-error-port */
  1, /* 248 open-input-string */
  1, /* 249 open-output-string */
  1, /* 250 get-output-string */
  1, /* 251 open-input-bytevector */
  1, /* 252 open-output-bytevector */
  1, /* 253 get-output-bytevector */
  1, /* 254 %open-file-port */
  1, /* 255 close-port */
  1, /* 256 %port-read-char */
  1, /* 257 %port-peek-char */
  1, /* 258 %port-write-char */
  1, /* 259 %port-write-string */
  1, /* 260 %port-read-u8 */
  1, /* 261 %port-peek-u8 */
  1, /* 262 %port-write-u8 */
  1, /* 263 %port-write-bytevector */
  1, /* 264 current-jiffy */
  1, /* 265 jiffies-per-second */
  1, /* 266 current-second */
  1, /* 267 sin */
  1, /* 268 cos */
  1, /* 269 tan */
  1, /* 270 asin */
  1, /* 271 acos */
  1, /* 272 %atan1 */
  1, /* 273 %atan2 */
  1, /* 274 exp */
  1, /* 275 %log1 */
  1, /* 276 make-rectangular */
  1, /* 277 make-polar */
  1, /* 278 real-part */
  1, /* 279 imag-part */
  1, /* 280 magnitude */
  1, /* 281 angle */
  3, /* 282 bitwise-and */
  3, /* 283 bitwise-ior */
  3, /* 284 bitwise-xor */
  3, /* 285 bitwise-not */
  3, /* 286 arithmetic-shift */
  1, /* 287 %make-read-error */
  3, /* 288 symbol->string */
  3, /* 289 string->symbol */
  1, /* 290 random-bytes */
  1, /* 291 random-integer */
  1, /* 292 nvs-get */
  1, /* 293 nvs-set! */
  1, /* 294 nvs-delete! */
  1, /* 295 uptime-ms */
  1, /* 296 sched-me-to-os! */
};

/* 0: not a categorized helper; otherwise 1 + category bit index */
static const uint8_t an_prim_hcat[AN_PRIM_COUNT] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2,
  3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const char *const an_hcat_name[AN_HCAT_COUNT] = {
  "learn",
  "model",
  "event",
};

static const uint8_t an_prim_arity[AN_PRIM_COUNT] = {
  0, 1, 2, 2, 2, 2, 1, 2, 1, 2, 2, 2, 2, 2, 0, 0, 2, 2, 2, 2, 2, 3, 2, 2, 2,
  2, 1, 1, 2, 1, 0, 2, 1, 1, 0, 1, 0, 1, 3, 4, 1, 1, 4, 3, 3, 2, 1, 1, 2, 1,
  1, 1, 1, 1, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 1, 2, 1, 2,
  3, 3, 5, 2, 3, 1, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 2, 1, 0, 2, 1, 1, 2, 3, 2, 3, 2, 3, 5, 4, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 1, 2, 2, 1, 3, 2, 2, 1, 2, 2, 1, 2, 3, 0, 0, 0, 0, 0, 0, 0, 1, 2,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 3, 1, 1, 1,
  2, 2, 1, 1, 1, 1, 1, 0, 2, 1, 0, 2, 2, 1, 2, 2, 1, 1, 2, 2, 2, 3, 2, 1, 3,
  1, 2, 3, 1, 0, 3, 0, 0, 1, 1, 3, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0,
  1, 1, 0, 1, 3, 1, 1, 1, 2, 2, 1, 1, 2, 2, 0, 0, 0, 1, 1, 1, 1, 1, 1, 2, 1,
  1, 2, 2, 1, 1, 1, 1, 2, 2, 2, 1, 2, 2, 1, 1, 1, 1, 1, 2, 1, 0, 0,
};

static const char *const an_prim_name[AN_PRIM_COUNT] = {
  "return",
  "pop",
  "+",
  "-",
  "*",
  "/",
  "display",
  "apply",
  "not",
  "=",
  "<",
  ">",
  "<=",
  ">=",
  "restore",
  "reserved-1",
  "modulo",
  "remainder",
  "for-each",
  "map",
  "list-ref",
  "list-set!",
  "append",
  "eqv?",
  "eq?",
  "equal?",
  "usleep",
  "device-configure!",
  "gpio-set!",
  "gpio-toggle!",
  "get-board-id",
  "cons",
  "car",
  "cdr",
  "read-char",
  "read-string",
  "read-line",
  "list->string",
  "i2c-read-byte!",
  "i2c-write-byte!",
  "null?",
  "pair?",
  "spi-transceive!",
  "i2c-read-list!",
  "i2c-write-list!",
  "with-exception-handler",
  "raise",
  "raise-continuable",
  "%error",
  "error-object?",
  "error-object-message",
  "error-object-irritants",
  "read-error?",
  "file-error?",
  "dynamic-wind",
  "list?",
  "string?",
  "char?",
  "keyword?",
  "symbol?",
  "procedure?",
  "primitive?",
  "boolean?",
  "number?",
  "integer?",
  "real?",
  "rational?",
  "complex?",
  "exact?",
  "inexact?",
  "i2c-read-bytevector!",
  "bytevector?",
  "%make-bytevector",
  "bytevector-length",
  "bytevector-u8-ref",
  "bytevector-u8-set!",
  "%bytevector-copy",
  "%bytevector-copy!",
  "bytevector-append",
  "i2c-write-bytevector!",
  "floor",
  "floor/",
  "ceiling",
  "truncate",
  "round",
  "rationalize",
  "floor-quotient",
  "floor-remainder",
  "truncate/",
  "truncate-quotient",
  "truncate-remainder",
  "numerator",
  "denominator",
  "exact-integer?",
  "finite?",
  "infinite?",
  "nan?",
  "zero?",
  "positive?",
  "negative?",
  "odd?",
  "even?",
  "square",
  "sqrt",
  "exact-integer-sqrt",
  "expt",
  "gpio-get",
  "vm-reset!",
  "%make-string",
  "string",
  "string-length",
  "string-ref",
  "string-set!",
  "string=?",
  "substring",
  "%string-append",
  "%string-copy",
  "%string-copy!",
  "%string-fill!",
  "fill-rect!",
  "wait-frame",
  "key-down?",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "%learn-ref",
  "learn-ewma-update!",
  "learn-ewma-zscore",
  "learn-ewma-mean",
  "learn-cms-add!",
  "learn-cms-query",
  "learn-cms-freq",
  "learn-cms-decay!",
  "learn-hist-add!",
  "learn-hist-quantile",
  "learn-hist-decay!",
  "learn-lin-score",
  "learn-lin-update!",
  "learn-state-hash",
  "learn-snapshot!",
  "learn-restore!",
  "learn-reference-hash",
  "model-loaded?",
  "model-cost",
  "model-hash",
  "model-choose",
  "model-choose-ids",
  "event-input",
  "event-input-text",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "reserved",
  "set-car!",
  "set-cdr!",
  "make-vector",
  "vector-ref",
  "vector-set!",
  "vector-length",
  "vector?",
  "%values",
  "call-with-values",
  "%guard",
  "exact",
  "inexact",
  "char->integer",
  "integer->char",
  "actor-spawn",
  "actor-self",
  "actor-send!",
  "actor-recv!",
  "actor-yield!",
  "actor-watch-irq!",
  "%file-open",
  "%file-close",
  "%file-read",
  "%file-write",
  "file-exists?",
  "delete-file",
  "sock-connect",
  "sock-listen",
  "sock-accept",
  "sock-recv",
  "sock-send",
  "sock-close",
  "pwm-set!",
  "adc-read",
  "uart-write!",
  "uart-read",
  "wdt-init!",
  "wdt-feed!",
  "wifi-connect!",
  "wifi-disconnect!",
  "wifi-status",
  "link-send!",
  "link-recv",
  "sock-connect-tls",
  "eof-object",
  "eof-object?",
  "port?",
  "input-port?",
  "output-port?",
  "textual-port?",
  "binary-port?",
  "input-port-open?",
  "output-port-open?",
  "current-input-port",
  "current-output-port",
  "current-error-port",
  "open-input-string",
  "open-output-string",
  "get-output-string",
  "open-input-bytevector",
  "open-output-bytevector",
  "get-output-bytevector",
  "%open-file-port",
  "close-port",
  "%port-read-char",
  "%port-peek-char",
  "%port-write-char",
  "%port-write-string",
  "%port-read-u8",
  "%port-peek-u8",
  "%port-write-u8",
  "%port-write-bytevector",
  "current-jiffy",
  "jiffies-per-second",
  "current-second",
  "sin",
  "cos",
  "tan",
  "asin",
  "acos",
  "%atan1",
  "%atan2",
  "exp",
  "%log1",
  "make-rectangular",
  "make-polar",
  "real-part",
  "imag-part",
  "magnitude",
  "angle",
  "bitwise-and",
  "bitwise-ior",
  "bitwise-xor",
  "bitwise-not",
  "arithmetic-shift",
  "%make-read-error",
  "symbol->string",
  "string->symbol",
  "random-bytes",
  "random-integer",
  "nvs-get",
  "nvs-set!",
  "nvs-delete!",
  "uptime-ms",
  "sched-me-to-os!",
};

#endif
