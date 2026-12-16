# Audit 2026-12-16 — Chronon3d

Snapshot: `d7c4ff1489684e6c1edd604a74ffc26670612f97`. Remediation locale applicata il 2026-12-16; run GitHub Actions, libabigail reale, build/ctest ASAN completi e misure GPU non eseguibili in questa sessione.

- [~] P1 [Ripristinare confronto ABI con baseline immutabile](01-P1-ABI-VCPKG.md) — provisioning symlink `abi-baseline/vcpkg_bootstrap -> VCPKG_ROOT` e fixture gate (`PASS/FAIL/missing`) verdi; workflow YAML valido, `ABI_BASELINE_REF` invariato; CI/libabigail reale da confermare.
- [~] P1 [Correggere header libavcodec nel build sanitizer](02-P1-ASAN-FFMPEG.md) — preset `linux-asan`/`linux-asan-native` con feature `native-ffmpeg` e `CHRONON3D_ENABLE_VIDEO/NATIVE_FFMPEG=ON`; configure locale rc 0 e 3 TU compilati con flag ASAN; build/ctest completi da confermare.
- [~] P1 [Ripristinare misurazione profilo video](03-P1-VIDEO-PROFILE.md) — `linux-profile-video` con `native-ffmpeg`, `git_sha` + report su configure failure, validator metriche con test 5/5 e nightly con log/`if: always()`; nightly reale e build video completo da confermare.
- [~] P1 [Certificare parità e regressione cache rounded image/avcC](04-P1-RENDER-PARITY.md) — helper chiave rounded crop condiviso + test hit/miss/invalidazione (TU compilato), assert avcC muxed==probe; test binari/native/GPU e issue #67/#69 aperti.
