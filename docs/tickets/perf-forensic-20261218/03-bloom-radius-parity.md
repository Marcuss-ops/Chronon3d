# 03 — [P1] Bloom: ottimizzare raggi piccoli e piramide senza alterare halo

**Stato:** aperto / da implementare o certificare. **Data:** 2026-12-18. **Owner tecnico:** Chronon3d. Fonte: report telemetrico fornito (13–17/12), repository main consultato il 18/12; i dati live non sono stati riletti. I target sono proposti, non risultati già ottenuti.

## Evidenza
src/render_graph/nodes/effect_stack_node_native_detail.cpp:139–155,256–304: use_bloom_pyramid solo per radius >10, scratch/piramide già Rgba16Float; commento esplicito: downsampling indiscriminato ha cambiato l'effetto approvato. Report bloom+scanlines 5,6–6,6 FPS, non prova isolata del bloom.
## Implementazione
1. Riprodurre stesso input con bloom solo, scanlines solo e combinazione, raggio 0/1/4/8/10/10,1/16/24/96; catturare GPU timestamps di threshold/extract, blur mips, upsample, composite, allocazioni e bandwidth effettiva. Testare range HDR sopra 1, soglia e intensità.
2. Per raggi piccoli mantenere halo oracle, sostituire blur con kernel tiled del ticket 02; evitare scratch full-res superfluo per radius 0/effetto nullo. Per raggi grandi scegliere scala/downsample e peso dei mip calibrati sul profilo radiale dell'oracle; continuità in corrispondenza della soglia 10. Evitare binarizzare bloom o rimuoverlo dal preset.
3. Estrarre e combinare bright-pass in lineare, accumulo FP32, scratch FP16 dove feature Vulkan e test lo consentono; allocare solo mip necessari per raggio/dimensione e riusare superfici dopo completion fence, non al solo termine della funzione. Verificare su warm daemon e cancel/device loss.
4. Confrontare energia del halo, profilo radiale, centro, clipping, alpha e output tonemapped, non solo SSIM globale che nasconde difetti localizzati. Definire tolleranze con preview approvata. Fissare shader version nel fingerprint/cache.
## Accettazione
- Golden oracle e parity cross-backend, nessuna discontinuità visiva al raggio 10, nessun leak o device loss su 100 clip.
- Target misurabile: P95 bloom GPU ms almeno 30% inferiore nei preset pesanti senza calo qualità, memoria peak non superiore; evidenziare eventuale trade-off, non promettere 150–300 FPS.
- Flag separata dalla piramide Gaussian; rollback all'attuale soglia e kernel se parity fallisce.

## Tracciamento
https://github.com/Marcuss-ops/Chronon3d/issues/73
