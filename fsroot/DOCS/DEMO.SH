# DEMO.SH - sample script for /BIN/SH.ELF:   sh /DOCS/DEMO.SH
# One command per line, ; separates commands, # starts a comment.
echo "== BpOS script demo =="
version
date
echo "programs in /BIN:"; ls /BIN | wc
cat /DOCS/POEM.TXT | grep the | sort > /DEMO.TXT
echo "lines with 'the', sorted:"; cat /DEMO.TXT | head -n 3
wc /DEMO.TXT
rm /DEMO.TXT
nosuchcommand
echo "last exit code: $?"
echo "== done =="
