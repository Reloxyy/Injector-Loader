# Marker payload for the external launch path. Writes a file and exits so the
# loader's ShellExecute branch can be verified without any game on the machine.

import os
import sys
import tempfile

marker = os.path.join(tempfile.gettempdir(), "rlx_external.txt")
with open(marker, "w", encoding="utf-8") as handle:
    handle.write("external=python argv=%s pid=%d\n" % (sys.argv[0], os.getpid()))
