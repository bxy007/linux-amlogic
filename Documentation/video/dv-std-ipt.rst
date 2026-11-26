Standard Dolby Vision direct target IPT experiment
=================================================

``dv_std_ipt`` is a default-off SC2/G12 standard-DV experiment. It selects the
direct-output-IPT recipe previously tested as mark14. It is separate from
``dv_std_ycc``; when both are enabled, YCC takes precedence for YCbCr sources,
while IPT-encoded sources (``signal_color_space == 2``, reported by
``dv_std_ycc_status`` as ``reason=source_ipt``) are tried on direct IPT on
the same VSYNC. The original STDV path handles unsupported sources and
direct-route validation failures.

Control and scope
-----------------

The parameters are in ``/sys/module/amdolby_vision/parameters/``::

  echo Y > dv_std_ipt
  cat dv_std_ipt_status
  echo N > dv_std_ipt

Only SC2 or G12 (e.g. S922X) with the new STB algorithm, a Dolby source
described by valid YCC/PQ source DM (P7/P8) or full-range IPT-PQ-C2 source DM
matching the output IPT basis (P5), standard RGB8-tunnel output and PQ graphics
can enter this route. After a route transition, the driver waits two VSYNCs
before reading back the Core 1/2/3 control and scale registers. It also checks
Core 1 normalization when ``bypass_csc1=1``. A mismatch on the current request
restores native STDV and sets ``reason=hw_verify_failed``. A new source epoch
or a change to the route request permits another attempt. An explicit change
between IPT-only and YCC-preferred output renews the IPT request. Rewriting
the current setting preserves the failure.
LLDV, DV-as-HDR10, source RGB, non-matching P5 bases, non-PQ graphics, debug
overrides and unsupported matrices retain the original route. No LLDV/HDR10
optimization is implied.

``enabled`` is the request, ``active`` is the last submitted route,
``bypass_csc1`` indicates the Profile 5 unit-bypass sub-route, and
``request`` / ``handled`` track asynchronous requests. The status also gives a
fallback reason, error and source epoch/serial. Both status nodes expose
``verify_pending`` while the selected route awaits register readback.
``dv_std_ycc_status`` includes ``ipt_enabled``, ``ipt_active``,
``ipt_reason``, ``ipt_request`` and ``ipt_handled`` so the reader can
check both routes from a single submission. Hardware confirmation of an
active route requires matching request and handled counters and
``verify_pending=0``. ``gui_qualified=0`` records the experimental status
of the direct IPT graphics path.

Parameter construction
----------------------

The builder consumes original algorithm DM1/DM2/DM3 plus the corresponding
source and output ETSI DM. For YCC/PQ sources (P7/P8), it computes, without
kernel floating point::

  video A2B = row_normalize(inverse(output M2) * source M2), Q15
  target C2D = inverse(output M1), Q12
  graphics A2B = video A2B * inverse(native video A2B) * native graphics A2B

For full-range Profile 5 IPT-PQ-C2 sources whose M1/M2 and ``[0, 2048, 2048]``
offsets match the output IPT-PQ-C2 basis, Core1 CSC is bypassed with
binary-unit port normalization (``dm1[2..4] = 0x100000 / 0x08000000 / 2048``)
while Core1 Composer reshaping remains active, eliminating both Core1 and
Core3 ``depq1024 + l2pq128`` passes. Core2 graphics is rebased with ``At = I``
(``graphics A2B = inverse(native video A2B) * native graphics A2B``) and
``target C2D = inverse(output M1)``.

Rows are quantized with constrained nearest row sums. Video row normalization
is an explicit white-axis approximation, limited to 1/1024 relative gain; it is
not an exact equivalence for arbitrary RPU white points. Graphics keeps its own
derived white gain instead of normalizing it. Matrices must have supported
conditioning, positive linear input mixing and representable signed16 results.
Intermediate arithmetic is bounded/checked signed64. Invalid data and overflow
reject the complete bundle rather than using an earlier source's matrix.

The original video and graphics post-PQ bases must be equal. Both planes use
the target C2D. Core1 CSC remains enabled; video and graphics CVMs are bypassed.
Core3 uses mode1 with scale4096 and offsets0/2048/2048. Composer, source CSC,
input normalization, transfer selection, LUTs, output DM and creative metadata
are retained. There is no CPU pixel conversion or decoded-frame copy.

The original algorithm software caches remain original. A basis transition
forces all three cores together, including restoration. Retained-picture/OSD
updates use the matching source epoch; seek, stop, engine-off and mode changes
invalidate it. Each frame snapshots both route requests under one lock. A
policy change during preparation is applied on the following VSYNC, allowing
a supported P5 frame to stay on direct IPT through an IPT-only to
YCC-preferred switch. Requests blocked by the existing core-setting debug
flag are retried.

Known experimental limits
-------------------------

This is not a drop-in equivalence to native graphics CVM policy: its luminance
and saturation mapping are bypassed as part of changing the shared blend basis.
The renderer's PQ colours and graphics peak controls need their own checks.
Premultiplied texture alpha handed to nonlinear colour processing is an
independent issue also observed in the original standard-DV route. Do not call
zero-alpha/no-foreground measurements successful graphics validation.

Graphics A2B allows a derived row gain up to1025/1024. Linear RGB components
at most1024/1025 remain within its unit input domain; near10000-nit HDR graphics,
negative RGB, superwhite, arbitrary source matrices, spatial edges and all
receiver behaviour have not acquired full-domain qualification. The switch
must remain experimental/default-off until those boundaries are addressed.

Host arithmetic checks
----------------------

From the kernel tree::

  cc -std=gnu11 -O1 -g -Wall -Wextra -Werror \
     -fsanitize=address,undefined tools/testing/dv_std_ipt_test.c \
     -o /tmp/dv_std_ipt_test
  ASAN_OPTIONS=detect_leaks=0 /tmp/dv_std_ipt_test

The host test checks constrained rational quantization, real matrix fixtures,
failure atomicity, malformed metadata and bounded randomized inputs. It does
not simulate hardware PQ interpolation, blending, resampling or HDMI output.
