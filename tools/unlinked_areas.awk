# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# unlinked_areas.awk - one line per SDCC object: the source (-v src=...) and the size in bytes of each memory area
# that is not empty (XSEG / XISEG = XDATA, DSEG / OSEG = internal data, BSEG = bits, CSEG = code, CONST = constants).
# The Makefile's compile-only check of the modules that are not linked yet writes these lines to unlinked.txt.
function hex(h,    i, v) {
	v = 0
	h = toupper(h)
	for (i = 1; i <= length(h); i++)
		v = v * 16 + index("0123456789ABCDEF", substr(h, i, 1)) - 1
	return v
}
/^A (XSEG|XISEG|DSEG|OSEG|BSEG|CSEG|CONST) / {
	n = hex($4)
	if (n)
		out = out " " $2 "=" n
}
END { print src out }
