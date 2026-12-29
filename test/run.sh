# Runs every test on both builds at the same time.
cd "$(dirname "$0")"
P=${PYTHON:-python3}
$P test_kernel.py build dev "$@" & a=$!
$P test_kernel.py build release "$@" & b=$!
wait $a; x=$?
wait $b; y=$?
exit $((x | y))
