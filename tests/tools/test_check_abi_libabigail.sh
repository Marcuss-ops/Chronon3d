#!/usr/bin/env bash
# Fixture tests for tools/sdk/check_abi_libabigail.sh without real libabigail.
# A fake abidiff proves the gate passes identical inputs and fails mismatches.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCRIPT="$ROOT/tools/sdk/check_abi_libabigail.sh"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/bin" "$TMP/work"
printf 'baseline-elf' > "$TMP/baseline.so"
printf 'current-elf' > "$TMP/current.so"

cat > "$TMP/bin/abidiff" <<'FAKE'
#!/usr/bin/env bash
printf '%s\n' "${FAKE_ABIDIFF_OUTPUT:-ABI diff fixture}"
exit "${FAKE_ABIDIFF_RC:-0}"
FAKE
chmod +x "$TMP/bin/abidiff"

run_gate() {
  (
    cd "$TMP/work"
    env PATH="$TMP/bin:$PATH" \
        ABI_SO="$TMP/current.so" \
        ABI_BASELINE_SO="$TMP/baseline.so" \
        FAKE_ABIDIFF_RC="${FAKE_ABIDIFF_RC:-0}" \
        FAKE_ABIDIFF_OUTPUT="${FAKE_ABIDIFF_OUTPUT:-}" \
        bash "$SCRIPT"
  )
}

output="$(FAKE_ABIDIFF_RC=0 run_gate 2>&1)" || {
  echo "FAIL: identical ABI fixture did not pass: $output" >&2
  exit 1
}
[[ "$output" == *"GATE_PASS"* ]] || { echo "FAIL: missing GATE_PASS: $output" >&2; exit 1; }
test ! -e "$TMP/work/abi-diff.txt" || { echo "FAIL: abi-diff.txt left after pass" >&2; exit 1; }

set +e
output="$(FAKE_ABIDIFF_RC=1 FAKE_ABIDIFF_OUTPUT="symbol removed: fixture" run_gate 2>&1)"
rc=$?
set -e
[[ "$rc" -ne 0 ]] || { echo "FAIL: incompatible ABI fixture passed" >&2; exit 1; }
[[ "$output" == *"ABI changed"* ]] || { echo "FAIL: missing ABI changed diagnostic: $output" >&2; exit 1; }

set +e
output="$(env PATH="$TMP/bin:$PATH" ABI_SO="$TMP/missing.so" ABI_BASELINE_SO="$TMP/baseline.so" bash "$SCRIPT" 2>&1)"
rc=$?
set -e
[[ "$rc" -ne 0 ]] || { echo "FAIL: missing ABI_SO fixture passed" >&2; exit 1; }
[[ "$output" == *"ABI_SO"* ]] || { echo "FAIL: missing ABI_SO diagnostic: $output" >&2; exit 1; }

echo "PASS: ABI gate fixtures (identical green, mismatch red, missing input red)"
