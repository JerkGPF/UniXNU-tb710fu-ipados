#!/bin/bash
# Wait for the new kernel build/finalize to finish, then wait for the device
# (CDC or EDL), enter EDL if needed, flash slot A and restart the user110 loggers.
ROOT="${TB710FU_ROOT:-$(cd "$(dirname "$0")/../../../.." && pwd)}"
cd "$ROOT" || exit 1
START=$(date +%s)
while ps -p "$(cat log/watch110.pid)" >/dev/null 2>&1; do sleep 10; done
FM=$(stat -c %Y log/finalize109.log 2>/dev/null || echo 0)
PM=$(stat -c %Y work/restart/user110_payload/payload-report.json 2>/dev/null || echo 0)
VM=$(stat -c %Y work/restart/user110_flashable/vendor_boot.img 2>/dev/null || echo 0)
if [ "$FM" -ge "$START" ] && [ "$PM" -ge "$START" ] && [ "$VM" -ge "$START" ]; then
  echo "$(date '+%F %T') new build ready, starting auto_reflash110" >> log/auto_reflash110.out
  python3 -u log/auto_reflash110.py >> log/auto_reflash110_stdout.out 2>&1
else
  echo "$(date '+%F %T') watcher finished without a new build" >> log/auto_reflash110.out
fi
