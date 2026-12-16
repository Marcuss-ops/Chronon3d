# Ripristinare confronto ABI con baseline immutabile

Stato: PARTIAL_LOCAL — fix workflow e fixture gate verificati localmente il 2026-12-16; run GitHub Actions e libabigail reale non eseguiti
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49395618237

## Evidenza e impatto
Configure pinned ABI baseline fallisce perché CHRONON3D_VCPKG_TOOLCHAIN_FILE risolve a abi-baseline/cmake/../vcpkg_bootstrap/scripts/buildsystems/vcpkg.cmake inesistente; bootstrap segnala anche pathspec vcpkg sconosciuto. ABI_BASELINE_REF 6d09935be9f07ad48784e5725462f08b5cdb0f51.

## Remediation locale 2026-12-16
- [x] Ispezione wrapper baseline `6d09935`: `cmake/Chronon3DVcpkgToolchain.cmake` imposta senza override `${CMAKE_CURRENT_LIST_DIR}/../vcpkg_bootstrap/scripts/buildsystems/vcpkg.cmake`; il path non è tracciato nella baseline, quindi è esponibile senza modificare sorgenti o ref.
- [x] `.github/workflows/abi.yml`: `lukka/run-vcpkg@v11` con `vcpkgDirectory: ${{ env.VCPKG_ROOT }}`; nuovo step fail-fast che verifica `test -f ${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake`, crea `abi-baseline/vcpkg_bootstrap` come symlink a `${VCPKG_ROOT}`, verifica il toolchain via symlink e controlla che la baseline non abbia modifiche tracciate.
- [x] Aggiunto `tests/tools/test_check_abi_libabigail.sh`: fixture con `abidiff` finto per ABI identica (verde, `GATE_PASS`, nessun `abi-diff.txt` residuo), mismatch (rosso con `ABI changed`) e input mancante (`ABI_SO`); eseguito in workflow e in locale: PASS.
- [x] Verifiche locali: YAML valido, `bash -n` OK, `git diff --check` rc 0, `ABI_BASELINE_REF` invariato; comando di run: `bash tests/tools/test_check_abi_libabigail.sh`.
- [x] Limiti dichiarati: run GitHub Actions non eseguito (nessun push); build baseline/corrente con vcpkg e confronto libabigail reale non eseguiti in locale (nessun `abidiff`/dipendenze CI predisposte); pathspec bootstrap segnalato dal ticket non riprodotto su runner.

## Definition of done
- [ ] Entrambe librerie costruite, confronto libabigail eseguito e verde, baseline pin invariato.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
