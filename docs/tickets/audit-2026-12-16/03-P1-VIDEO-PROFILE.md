# Ripristinare misurazione profilo video

Stato: OPEN — remediation non implementata
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49650086169

## Evidenza e impatto
Measure profile (video) fallisce configure failed: build/chronon/linux-profile-video/profile-configure.log. Core, extended e motion verdi. Causa finale nel log di configure non acquisito; possibile relazione con bootstrap ma non confermata.

## Procedura
1. Riprodurre il comando esatto del job video in .github/workflows/nightly.yml, con toolchain e cache key registrati; acquisire profile-configure.log come artifact anche quando fallisce.
2. Verificare CMakeError.log, dipendenze FFmpeg, toolchain vcpkg e feature video; risolvere la prima causa effettiva, non attribuirla automaticamente al bootstrap. Coordinare ticket 01/02.
3. Eseguire configurazione e build in clone clean senza cache, poi con cache; eseguire profiling e confrontare envelope con baseline senza alzare soglie arbitrariamente.
4. Aggiungere test del profilo video e check che metriche non siano vuote, finite e legate a SHA; ripetere nightly.

## Definition of done
- [ ] Profilo video produce misure valide e nightly completo verde; log disponibile anche in caso di failure.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
