#!/bin/sh
# End-to-end check of the command-line tool on the hand-computed tiny design.
set -eu
cd "$(dirname "$0")/.."
out=$(./build/sta -lib tests/data/tiny.lib -verilog tests/data/tiny.v -top tiny -sdc tests/data/tiny.sdc -paths 1)
fail=0
expect() {
  if printf '%s\n' "$out" | grep -Eq "$1"; then echo "ok   $2"; else echo "FAIL $2"; fail=1; fi
}
expect '^setup +1 +794\.550 '        "setup WNS 794.550"
expect '^hold +1 +113\.550 '         "hold WNS 113.550"
expect '^output_setup +1 +687\.000 ' "output setup WNS 687.000"
expect '^output_hold +1 +253\.000 '  "output hold WNS 253.000"
expect 'u_sub/u_inv/Y +R +3\.000 +35\.500 +35\.000 +63\.000' "worst path through the hierarchical inverter"
if ./build/sta -lib tests/data/tiny.lib -verilog tests/data/tiny.v -top nosuch -sdc tests/data/tiny.sdc >/dev/null 2>&1; then
  echo "FAIL bad top module is rejected"; fail=1
else
  echo "ok   bad top module is rejected"
fi
exit $fail
