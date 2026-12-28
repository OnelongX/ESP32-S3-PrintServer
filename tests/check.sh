#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
python3 package.py
cc -Wall -Wextra -Werror tests/identity.c -o tests/identity
tests/identity
cc -Wall -Wextra -Werror tests/remote.c main/drivers/remote/brother_7470d.c -o tests/remote
tests/remote
for unit in known portal cloud_routes;do
 cc -Wall -Wextra -Werror "tests/$unit.c" -o "tests/$unit"
 "tests/$unit"
done
cc -Wall -Wextra -Werror -Imain tests/setup.c main/wifi_setup_form.c -o tests/setup
tests/setup
node tests/web.cjs "$@"
node tests/panel.cjs "$@"
python3 tests/regressions.py "$@"
python3 tests/ipp-raster.py --ipp
bash tests/run.sh
bash tests/large.sh
