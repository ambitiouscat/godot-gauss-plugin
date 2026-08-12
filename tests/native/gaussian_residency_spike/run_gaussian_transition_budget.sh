#!/usr/bin/env bash
set -euo pipefail

script_root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_root}/../../.." && pwd)"
native_root="${repo_root}/native"
artifact_root="${repo_root}/tests/.artifacts/gaussian-transition-budget"
build_root="${artifact_root}/linux-build"
edition_build_root="${artifact_root}/linux-edition-build"
run_log="${artifact_root}/linux-run.log"

mkdir -p "${artifact_root}"
python3 "${script_root}/validate_transition_budget_fixture.py" \
    >"${artifact_root}/linux-fixture-validation.log"

cmake -S "${native_root}" -B "${build_root}" -G Ninja \
    -DGDSPATIAL_EDITION=complete \
    -DGDSPATIAL_CONTRACT_ONLY=ON \
    -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
cmake --build "${build_root}" \
    --target gdspatial_gaussian_transition_budget_test
"${build_root}/gdspatial_gaussian_transition_budget_test" \
    | tee "${run_log}"
grep -Fq "Gaussian transition budget spike: PASS" "${run_log}"
grep -Fq "required_device_peak=13571616" "${run_log}"
grep -Fq "required_transition_reserve=12228608" "${run_log}"
grep -Fq "total_minus_one=BUDGET_EXCEEDED" "${run_log}"
grep -Fq "reserve_minus_one=BUDGET_EXCEEDED" "${run_log}"
ctest --test-dir "${build_root}" --output-on-failure \
    -R '^gdspatial_gaussian_transition_budget$'

graph="${build_root}/gdspatial-target-graph.txt"
grep -Fxq \
    "gaussian_transition_budget_status=experimental_spike_only" \
    "${graph}"
grep -Fxq "gaussian_transition_budget_public_classdb_api=OFF" \
    "${graph}"
grep -Fxq "gaussian_transition_budget_edition_linkage=OFF" \
    "${graph}"
grep -Fxq \
    "gaussian_transition_budget_accounting=mutually_exclusive_stage_ledger" \
    "${graph}"
grep -Fxq \
    "gaussian_transition_budget_reserve=ceiling_not_physical_bytes" \
    "${graph}"

cmake -S "${native_root}" -B "${edition_build_root}" -G Ninja \
    -DGDSPATIAL_EDITION=complete \
    -DGDSPATIAL_CONTRACT_ONLY=ON \
    -DGDSPATIAL_BUILD_SKELETON_TESTS=OFF
edition_graph="${edition_build_root}/gdspatial-target-graph.txt"
grep -Fxq "gaussian_transition_budget_test_target=" "${edition_graph}"
available_targets="$(cmake --build "${edition_build_root}" --target help)"
if grep -Fq "gdspatial_gaussian_residency_prototype_spike" \
    <<<"${available_targets}"; then
    echo "Experimental spike library exists in the Edition-only graph." >&2
    exit 1
fi
if grep -Fq "gdspatial_gaussian_transition_budget_test" \
    <<<"${available_targets}"; then
    echo "Transition-budget test exists in the Edition-only graph." >&2
    exit 1
fi

echo "[gdspatial-gaussian-transition-budget] Linux PASS"
