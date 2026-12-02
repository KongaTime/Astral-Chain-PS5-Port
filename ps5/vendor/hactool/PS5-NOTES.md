The native preparation service uses the hactool source prepared by upstream's
`tools/build_hactool.py`, including its BKTR reader patches. The original MIT
license is in LICENSE. The bundled mbed TLS license and full Apache 2.0 text are
in mbedtls/. No keys or game files are included here.

Only library functions are linked; the command-line main is excluded. CMake
renames vendor `exit` calls to `ac_extract_abort`, which returns fatal extraction
errors to the worker's recovery point. The title owns progress, file copying,
hash verification and publishing. It does not invoke hactool's key-printing or
key-file parser functions. Nintendo signature checks are not the release identity
check: exact SHA-256 hashes of main/sdk/rtld, RomFS and its index select the build.

The library cleanup frees PFS0 headers and unrecognized NPDM buffers as well as
recognized ExeFS metadata; the command-line program previously relied on process
exit to reclaim those allocations.
