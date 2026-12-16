# Certificare parità e regressione cache rounded image/avcC

Stato: OPEN — remediation non implementata
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/commit/d7c4ff1489684e6c1edd604a74ffc26670612f97

## Evidenza e impatto
Commit auditato introduce cache content-addressed da source digest/crop/radius e riuso avcC muxed, lazy blur surface. Issue esistenti #67 (black frames Vulkan/NVENC) e #69 (Windows pixel parity); non sono nuove regressioni dimostrate.

## Procedura
1. Collegare issue #67 e #69 e ricontrollare riproduzione sui relativi fixture, GPU/driver e SHA; non duplicarle. Confrontare reference software e strict-native per frame e colori.
2. Aggiungere test invalidazione cache su digest, crop, radius e dimensioni; hit identici, miss a ogni cambio; test lifecycle/eviction e concorrenza senza riuso superficie in-flight.
3. Verificare avcC muxed con stream reale e output ffprobe solo come verifica indipendente; test SPS/PPS cambiati, keyframe e concat; assicurare che lane copy rifiuti mismatch.
4. Misurare cold/warm e memoria VRAM su scene identiche, includere blur half/full e confrontare output con golden; eseguire canary RenderingGen e aggiornare issue esistenti con prove.

## Definition of done
- [ ] Parità visiva, cache e codec dimostrati su matrix supportata; issue chiuse solo con evidenza, nessun cambio a soglia senza review.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
