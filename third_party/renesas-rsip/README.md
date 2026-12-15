# RSIP-E50D random generator

These files come from [Renesas FSP v6.7.0](https://github.com/renesas/fsp/tree/v6.7.0/ra/fsp/src/r_rsip_protected/crypto_procedures_protected/src/rsip).
They retain the upstream source with LF line endings. The BSD 3-Clause
terms are in `LICENSE`.

The register accessors, status codes and utilities come from
`common/primitive`. The other files come from `ra/primitive/ra_rsip_e50d`.
The TikuOS RA8P1 port follows the open sequence in
`ra/private/ra_rsip_e5xx/r_rsip_hal.c` and calls the random generator
`r_rsip_p20` selected in `r_rsip_wrapper.h`. The build supplies the
`WAIT_STS` hook through `arch/ra8p1/tiku_rsip_wait.h`.
