# Open issues

Findings from the 14 December 2026 review. The DST track that starts on the area audio sector is fixed in 1.0.1. A closing-track read that continues past the area's last audio sector is fixed in 1.0.3.

## A short uncompressed sector before the area's last sector still fails the read

`ReadDirect` throws `uncompressed sector audio size is not constant` when a sector before the area's last audio sector has a different audio payload. `HostRead` returns `STATUS_UNEXPECTED_IO_ERROR` for that read.

The 16 December 2026 library scan failed on the closing track of each album. Those sectors were measured. On 10cc *The Original Soundtrack* the area's last sector (LSN 885386) carries 1344 audio bytes, and the next sector does not parse. On Depeche Mode *Playing The Angel* the last DST frame ends in LSN 462131 (frame 235427), and LSN 462132 does not parse. 1.0.3 stops at that sector. The TOC duration on the 10cc track asks for 2000 bytes past the audio in the sectors; those bytes are the DSF block pad.

Lines written before the virtual path was added to the log named no file, so the disc that produced the 14 December 2026 lines is not identified.
