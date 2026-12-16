# Ripristinare confronto ABI con baseline immutabile

Stato: OPEN — remediation non implementata
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49395618237

## Evidenza e impatto
Configure pinned ABI baseline fallisce perché CHRONON3D_VCPKG_TOOLCHAIN_FILE risolve a abi-baseline/cmake/../vcpkg_bootstrap/scripts/buildsystems/vcpkg.cmake inesistente; bootstrap segnala anche pathspec vcpkg sconosciuto. ABI_BASELINE_REF 6d09935be9f07ad48784e5725462f08b5cdb0f51.

## Procedura
1. Leggere .github/workflows/abi.yml e cmake/Chronon3DVcpkgToolchain.cmake nella baseline e corrente; stampare solo realpath e presenza toolchain, verificare precedenza preset/cache/env in try_compile.
2. Provisionare vcpkg al VCPKG_COMMIT dichiarato; verificare file scripts/buildsystems/vcpkg.cmake con test -f. Correggere bootstrap che tratta una directory esterna come gitlink senza ignorare errori reali.
3. Configurare baseline in build dir pulita con path assoluto e propagazione della variabile al try_compile secondo CMake; evitare modifiche al codice baseline o spostamento del ref per farlo passare.
4. Compilare chronon3d_c per baseline e corrente con stessa toolchain, flags e dipendenze; eseguire tools/sdk/check_abi_libabigail.sh con i due ABI_SO.
5. Provare fixture ABI incompatibile (deve fallire) e baseline identica (verde); documentare eventuale breaking change con versioning deliberato.

## Definition of done
- [ ] Entrambe librerie costruite, confronto libabigail eseguito e verde, baseline pin invariato.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
