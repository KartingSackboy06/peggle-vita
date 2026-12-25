#!/bin/sh
# First Peggle translation run. Usage (from anywhere):
#   sh tools/run_translate.sh "<folder that contains PeggleGame_src and SexyFramework_src>"
set -e
cd "$(dirname "$0")/.."
SRC="$1"
if [ -z "$SRC" ]; then echo 'usage: sh tools/run_translate.sh "<folder with PeggleGame_src and SexyFramework_src>"'; exit 1; fi
python3 tools/prep_peggle_src.py "$SRC" work_src
dotnet build Cs2Cpp -nologo -v q 2>&1 | tail -15
dotnet run --project Cs2Cpp --no-build -- out_all work_src/PeggleGame_src work_src/SexyFramework_src shims_cs 2>&1 | tee translate_log.txt | tail -40
echo
echo "--- progress history (translate_history.txt) ---"
cat translate_history.txt 2>/dev/null || true
echo
echo "Done. Please upload out_all/report.txt (and translate_log.txt if the run failed or looked wrong)."
