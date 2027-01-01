# kernel/crypto/

The crypto service: hashes, MACs, AES and ChaCha20 with their modes, random
bytes, and public-key operations on P-256, P-384, X25519 and RSA.  One API,
`tiku_crypto.h`; the chip's engine or the software in `sw/` is under it, and
both give the same bytes.  `make TIKU_CRYPTO_ENABLE=1` builds the service
for programs, with `/sys/crypto`, `/dev/random`, the shell's `crypto`
command and BASIC's `RANDOM$`, `SEAL$` and `OPEN$`; it is on by default on
the Apollo510.  Without the variable the crypto kit
(`tikukits/crypto/`), whose algorithms are names for these files, still
links what it calls.  `crypto.mk` is the list of sources both use.

## Layout

```
tiku_crypto.h/.c        the API; which provider runs an operation; hashes, AES
tiku_crypto_mac.c       HMAC and HKDF
tiku_crypto_random.c    the generator; needs the port's entropy source
tiku_crypto_ec.c        P-256 and P-384 points, ECDSA, ECDH
tiku_crypto_x25519.c    X25519
tiku_crypto_rsa.c       RSA signature checks
tiku_crypto_keys.c      key pairs and signatures made with the generator
tiku_crypto_internal.h  what these files share; programs do not include it
sw/                     the software provider, one call for each engine call
```

## The engine

`hal/tiku_crypto_engine.h` is the contract and `hal/tiku_crypto_hal.h` says
which port has what:

- `TIKU_CRYPTO_ENGINE`: the port runs whole operations
  (`arch/ambiq/tiku_crypto_arch.c` and `tiku_crypto_pk_arch.c`, the
  Apollo510's CryptoCell-312).
- `TIKU_CRYPTO_AES_UNIT`: the port runs single AES blocks, under the modes
  of `sw/tiku_crypto_sw_aes.c` (`arch/msp430/tiku_crypto_arch.c`).
- `TIKU_CRYPTO_SHA256_BLOCK`: the port has SHA-256's block function in
  assembly, which the software provider calls
  (`arch/msp430/tiku_sha256_arch.S`).
- `TIKU_CRYPTO_VECTOR`: a vector unit runs ChaCha20 and Poly1305 for the
  software provider (`arch/common/crypto/`, Cortex-M55 and Cortex-M85).
  ChaCha20 takes messages above 64 bytes, four blocks at a time; Poly1305
  takes those from 256 bytes, four blocks at a time, with the key's first
  four powers.  On the TikuComputer-Apollo at 96 MHz it seals 4 KB in
  0.46 ms and 11.6 µJ, where AES-GCM on the engine takes 0.31 ms and 9.3 µJ.
- None: software.  The Nordic and ESP32-P4 engines are reached from the
  crypto kit (`TIKU_CRYPTO_HW`) and not from here.

An engine takes a message from the length at which it costs less energy than
the software, power-up included: `TIKU_CRYPTO_ARCH_*_MIN` in the port's
header, from measurements.  `tiku_crypto_hold()` keeps the engine powered
across a batch, and it then takes any length.  The first use checks the
engine against known answers.  An operation that fails is counted, run
again in software, and the check repeats before the engine's next use; a
message in place that the engine lost returns `TIKU_CRYPTO_ERR_ENGINE`.

## Rules

- A new operation has a software version in `sw/` that gives the same
  bytes, and the engine's result is tested against it.
- Calls come from a process or a worker, never from an interrupt handler.
  The engine, the generator and the public-key code each have a lock; one
  public-key operation runs at a time.
- Nothing a private key or a nonce decides may set a branch or an address.
  Bits become masks, tables are read whole, and a secret point starts from
  a random multiple.  GHASH on a 16-bit CPU looks up a table in SRAM, which
  no cache is in front of there.
- A result made with a private key is checked before it is returned, and a
  peer's public key before it is used.
- Buffers that held a key are wiped with `tiku_crypto_sw_wipe()`; the
  compiler drops a `memset()` nothing reads.
- No file here includes `tikukits/`; the kit calls these files.
- No setting that outlasts a reset is written: no OTP, no key slot, no
  life-cycle state.

## What a user sees

| | |
|---|---|
| `/sys/crypto/engine` | the engine's name, or `none` |
| `/sys/crypto/algs` | each algorithm, `software` or `engine <n>` for messages from n bytes |
| `/sys/crypto/mode` | `auto`, or `sw` to leave the engine out |
| `/sys/crypto/ops` | operations by the engine, by software, and engine errors |
| `/sys/crypto/power` | engine power-ups, and holds open now |
| `crypto hash [alg] <path>` | a file's digest |
| `crypto test` | known answers, on the engine and in software |
| `crypto bench` | the time of each operation, on both |

On the Apollo510 the last two include the public-key operations.  On other
parts `EXTRA_CFLAGS=-DTIKU_SHELL_CRYPTO_PK=1` adds them, and 0 leaves them out
of an Apollo510 image: they take about 10 KB of code and as much RAM.

`SEAL$(key$, text$)` is the Base64 of a 12-byte random nonce, the text in
AES-256-GCM and its 16-byte tag.  The AES key is HMAC-SHA256 of the bytes
`TikuBASIC SEAL$` under `key$`, so `key$` carries the whole strength:
`RANDOM$(32)` makes a good one, a word does not.

## Tests

- Host, in TikuBench `tests/host/kernel`: `test_crypto_sw.c`,
  `test_crypto_mac.c` and `test_crypto_pk.c` on published vectors;
  `test_crypto_random.c`; `test_crypto_cmd.c` for the shell command;
  `test_crypto_ambiq.c` over a model of the CryptoCell; and
  `test_crypto_sw.c` again over a model of the MSP430's unit.  The mutation
  lists are `mutations/ambiq.py` and `mutations/msp430.py`.
- Host, in `tests/host/python`: `test_chacha20.py` and `test_poly1305.py` run
  the vector code on a model of its instructions, against the C version and
  against Python's integers, each with planted faults.
- Host, in `tests/host`: `test_basic_seal.c` for the BASIC words, and
  `tls_interop/` against OpenSSL.
- Board: the kernel suite's `crypto-engine` category compares the engine
  with the software, and `kits-crypto` runs the kit's names.
