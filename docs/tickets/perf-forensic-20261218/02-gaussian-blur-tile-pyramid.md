# 02 — [P1] Blur Gaussian full-res: tiling, piramide e parity visiva

**Stato:** aperto / da implementare o certificare. **Data:** 2026-12-18. **Owner tecnico:** Chronon3d. Fonte: report telemetrico fornito (13–17/12), repository main consultato il 18/12; i dati live non sono stati riletti. I target sono proposti, non risultati già ottenuti.

## Evidenza
src/backends/vulkan/shaders/blur.comp:4–5,31–43,107–143: storage rgba32f; shared memory presente per box_kernel==2, non per Gaussian box_kernel==0. A sigma 24, extent 72, 145 tap per pass. 1920×1080×290×16 ≈ 9,62 GB/frame di letture LOGICHE, non banda DRAM misurata: cache e reuse possono abbatterla. Il report osserva 38,4 FPS senza altri effetti; attribuzione per-pass ancora da misurare. Collegato a #71.
## Implementazione
1. Preparare bench Release su A4000: clip con sfondo statico/mobile, gradienti, bordi, alpha e blur 0/1/4/10/24/48/96. Timestamp GPU per downsample/H/V/upsample, occupazione, global traffic, dispatch, VRAM e frame wall; disabilitare cache per cold e misurare warm separato.
2. Implementare kernel Gaussian separabile tiled per il ramo 0: cooperative load della tile con halo lungo asse, clamp border identico all'oracle, unica sync dopo caricamento, pesi normalizzati precomputati in buffer/constant; invocazioni fuori extent partecipano alla barriera, poi non scrivono. Dimensionare tile/halo sui limiti shared memory del device e split per raggio enorme; niente accessi fuori bounds. Specializzare H e V, formato e raggio. Conservare precisione FP32 dell'accumulatore.
3. Implementare modalità candidata downsample 2x/4x con filtro antialias, sigma/raggio riscalati in coordinate mip, blur separabile, upsample bilineare. Selezionare per risoluzione e raggio dopo calibrazione, non applicare 1/4 a ogni blur indiscriminatamente. Cache per source hash, frame/timestamp, geometria, blur e pipeline version; cache statica non riusata su video mobile. Conservare alpha premoltiplicato e spazio colore lineare.
4. Collegare native backend e render graph con capability/feature flag, descriptor/layout format matching, barrier compute-write→read e lifetime via fence/timeline; riutilizzare scratch bounded per lane. Se manca supporto, usare oracle full res; loggare backend e motivo fallback.
5. Golden CPU/GPU su immagini sintetiche e sequenze reali, confrontare bordi, profilo del kernel, PSNR/SSIM (soglie iniziali da validare, es. SSIM >=0,995 sullo sfondo), temporal flicker, zero black/torn frames; revisionare visivamente effetti sul compositing finale. Non cambiare estetica per raggiungere FPS.
## Accettazione
- Vulkan validation e test esistenti verdi; tutti i raggi incl. 0, dimensioni dispari, halo superiore alla tile e alpha 0/1.
- Misurazione almeno 3 run su identico hardware/build: target iniziale >=2x riduzione GPU ms del blur a raggio 24 senza regressione qualità/VRAM; dati P50/P95 per pass/lane e throughput aggregato. 200x o 0,3 ms non garantiti.
- Canary 1 lane poi 2/3 dopo ticket VRAM; rollback via flag verso oracle senza cambiare contratti output.

## Tracciamento
https://github.com/Marcuss-ops/Chronon3d/issues/72
