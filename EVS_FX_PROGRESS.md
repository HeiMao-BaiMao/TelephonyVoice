# EVS FX 固定小数点ビルド進捗メモ

> 作成日: 2026-06-17  
> 目的: `TELEPHONY_USE_EVS_FX=ON` で `TelephonyRunner` がリンクできるようにする。`external/3gpp-evs` は読み取り専用（編集禁止）とし、親リポジトリ側のヘルパー `*_fx.c` と `cmake/3gpp-evs.cmake` の改修で未解決シンボルを埋めていく。

---

## 0. 2026-10-06 追記 — 実行時は「ほぼ無音」ではなく、短区間は正しく動く

以下の記述 (§1 以降) は 2026-06 時点の記録で、**音声品質に関する結論は古い**。
2026-10-06 に現行 HEAD でビルド・実行して確認した事実は次のとおり
(すべてクリーンビルド、診断用プリントなしでの実測)。

| 項目 | 実測値 |
|---|---|
| ビルド | 4 構成すべて成功。FX は 928 ターゲット、`TelephonyRunner.exe` まで **`LNK1120` = 0** |
| 短い入力 (ステレオ 0.40〜0.50 秒 ≒ 25 コーデックフレーム) | **完走** (終了コード 0)。float 参照実装の出力と相関 0.994、レベルも同等 (RMS -12.5 dBFS / float -12.4 dBFS) |
| 長い入力 (0.60 秒 ≒ 30 フレーム以上) | 約 32 フレーム相当を処理した時点で **`0xC0000409`** (スタック破壊検出) で異常終了。モノラル/ステレオ、サンプルレート・帯域・ビットレートを問わず再現し、**入力長だけで決まる** (同一入力なら毎回同じ位置) |
| 旧記録の「ほぼ無音 (max 467)」 | 誤り。実測は float 版と同等レベル |

> 補足: 診断用の `fprintf` を親リポジトリ側ヘルパーに入れたビルドでは
> モノラル 2.7 秒が完走した。これはメモリ配置が変わって破壊の被害が
> 別の場所に移ったためで、クリーンビルドでは再現しない。**「モノラルは
> 完走する」と結論してはいけない**。

同日に修正した親リポジトリ側の不具合（いずれも FX 専用）:

1. `evs_api_fx.c` — `Decoder_State_fx::bit_stream_fx` を確保していなかった
   (NULL 参照で初回デコード時に `0xC0000005`)。
2. `evs_api_fx.c` — オールゼロフレームが `div_s()` のゼロ除算 `abort()` を
   引き起こしていたため、無音フレームは長さ 0 の G.192 として送出。
3. `evs_api_fx.c` — エンコード側の G.192 直列化を完全インメモリ化
   (参照 `write_indices_fx()` とバイト等価を確認)。共有固定名一時ファイル
   (`evs_tandem.192`) のフォールバックも削除。
4. `evs_api_fx.c` — DTX を強制 OFF。FD-CNG スタブを通る DTX/SID 経路が
   メモリを破壊していた (DTX ON ではさらに早い段階で `0xC0000409`)。
5. `cldfb_fx.c` — CLDFB インスタンスを 8 個の静的プールからヒープ確保に変更。
   ステレオは 10 個のハンドルを必要とし、プール枯渇 → `openCldfb()` が NULL →
   参照側が無条件参照して初期化中に `0xC0000005` で落ちていた。

**残っている不具合**: 約 32 フレーム以降のメモリ破壊 (`0xC0000409`)。
`/GS-` を外した `evs-float-acelp` でも再現するため ACELP ブリッジではなく、
スタブ実装側 (FD-CNG / LPD 状態機械 / TCX 系) と推定される。次の一手は
デバッガ (cdb/WinDbg) か、デバッグ CRT・ASan 相当の検査ビルドでの特定。

### 2026-12-21 追記 — メモリ安全化の一部を修正、クラッシュは未解決

* `basic_utils_fx.c` の `BASOP_cfft` 非2冪フォールバックが `workBuffer` の終端から `double` を書き込んでいた
  バッファ外書き込みを修正（バッファ内の interleaved Word32 スクラッチを使用）。`lag_wind` の範囲外読み取りも修正。
* `evs_api_fx.c` の `evs_enc_process` を、最悪長の事前容量検査、全エラー経路でのインデックスクリア、
  スロット合計・スタック書込み上限の検証付きに変更。
* `helpers/acelp_float_wrap.c` の衝突シンボル `E_ACELP_toeplitz_mul` / `E_ACELP_innovative_codebook` を
  `evs_fx_float_*` にリネームし、`/FORCE:MULTIPLE` のリンク順依存を除去。
* 上記を反映した `x64-release-fx` で再実行: ステレオ0.4秒は終了コード0で完走するが、ステレオ0.6秒・
  既存モノラル2.7秒・合成モノラル0.4秒は依然 `0xC0000409`。破壊箇所の直接特定（デバッガ/ASan相当）と
  MODE2/TCX/FD-CNG 等のスタブ移植は残作業。

---

## 1. 現在の状態

| 項目 | 値 |
|---|---|
| 最終ビルド結果 | **`TelephonyRunner.exe` リンク成功・実行クラッシュ解消** |
| 最新 `LNK1120` | **0 未解決外部参照** (`tmp/fx_link_after_wave3.log`) |
| 初期 `LNK1120` | 138（`get_gain_fx` 実装前） |
| 削減数 | **138 シンボルすべて解決** |
| コミット | `c9d0b80` on branch `feature/evs-fx-link-helpers` |
| `evs_native` 実行 | クラッシュせず終了、出力 WAV 生成（当時の測定では小振幅。§0 の 2026-10-06 実測では float 版と同等のレベルと相関 0.994） |

### `LNK1120` の推移

| フェーズ | LNK1120 | 解決シンボル数 | ログ |
|---|---:|---:|---|
| 初期 | 138 | — | — |
| `get_gain_fx` | 137 | 1 | — |
| `lerp_fx` | 136 | 1 | — |
| `basop1616_fx` | 132 | 4 | — |
| `basop_extra_fx` Batch A | 129 | 3 | `tmp/fx_link_after_basop_extra_a_fresh.log` |
| `basop_extra_fx` Batch B | 126 | 3 | `tmp/fx_link_after_basop_extra_b.log` |
| `basop_extra_fx` Batch B 修正 | 126 | 0（数値修正） | `tmp/fx_link_after_basop_extra_b_fix.log` |
| `tns_base_fx` | 98 | 28 | `tmp/fx_link_after_tns_base.log` |
| `cldfb_fx` | 89 | 9 | `tmp/fx_link_after_cldfb.log` |
| Quick wins (`cast16`, `bufferCopyFx`, `getInvFrameLen`) | 86 | 3 | `tmp/fx_link_after_quick_wins.log` |
| `tec_tfa_tbe_fx` | **79** | 7 | `tmp/fx_link_after_tec_tfa.log` |
| `basic_utils_fx` | 74 | 5 | `tmp/fx_link_after_basic_utils.log` |
| Wave 2 (`pitch_fx` + `fdcng_enc_fx` + `fdcng_dec_fx`) | **47** | 27 | `tmp/fx_link_after_wave2.log` |
| Wave 2 duplicate fix | 47 | 0（重複定義修正） | `tmp/fx_link_after_wave2_dupfix.log` |
| Wave 3 (`acelp_core_fx` + `core_enc_vad_fx` + `dec_postfilter_fx`) | **0** | 47 | `tmp/fx_link_after_wave3.log` |

## 2. 実装済み親リポジトリヘルパー

すべてルートディレクトリに配置し、`cmake/3gpp-evs.cmake` の `EVS_FX_EXTRAS_LIB_COM` 経由で `evs-lib-com-fx` にリンクしている。

| ファイル | 解決シンボル | 内容・備考 |
|---|---|---|
| `get_gain_fx.c` | `get_gain` | FX 用 `Word32 get_gain(Word16[], Word16[], Word16)`。float 版はシグネチャ/型が違うため親実装。 |
| `lerp_fx.c` | `lerp` | FX 用線形補間。負インデックス・ステージングのバグを修正済み。 |
| `basop1616_fx.c` | `idiv1616`, `imult1616`, `divide1616`, `divide3232` | 16/32 bit 固定小数点乗除算。`long long` 中間値。 |
| `basop_extra_fx.c` | `getScaleFactor16`, `getSqrtWord32`, `getNormReciprocalWord16`, `BASOP_Util_Divide3232_Scale`, `Dot_product12_offs`, `Dot_productSq16HQ`, `cast16`, `bufferCopyFx`, `getInvFrameLen` | BASOP ユーティリティ群。Batch B で指数・除算のレビュー指摘を修正。 |
| `tns_base_fx.c` | TNS アクセサ 28 シンボル | `Get/SetTns*`, `Encode/Decode*` 系。`rom_com_fx.c` の FX テーブルを使用。 |
| `cldfb_fx.c` | CLDFB 9 シンボル | `cldfbAnalysisFiltering`, `cldfbSynthesisFiltering`, `openCldfb`, `deleteCldfb`, `resampleCldfb`, `CLDFB_getNumChannels`, `cldfb_save/restore/reset_memory`。WOLA フィルタバンクの固定小数点化。 |
| `tec_tfa_tbe_fx.c` | TEC/TFA TBE 7 シンボル | `tfaCalcEnv_fx`, `tfaEnc_TBE_fx`, `tecEnc_TBE_fx`, `set_TEC_TFA_code_fx`, `procTecTfa_TBE_Fx`, `calcGainTemp_TBE_Fx`, `calcLoEnvCheckCorrHiLo_Fix`。 |
| `basic_utils_fx.c` | 基礎ユーティリティ 5 シンボル | `hp20`, `lag_wind`, `adapt_lag_wind`, `fft16`, `BASOP_cfft`。`hp20` は Q14 Butterworth HPF、`lag_wind`/`adapt_lag_wind` は FX ROM テーブルを使用、`fft16`/`BASOP_cfft` は既存 `DoRTFTn_fx()` をラップ。 |
| `pitch_fx.c` | Pitch family 8 シンボル | `pitch_ol_init_fx`, `pitch_ol_fx`, `pit_decode_fx`, `pit_Q_dec_fx`, `pit16k_Q_dec_fx`, `abs_pit_dec_fx`, `delta_pit_dec_fx`, `pitch_pred_linear_fit`。ピッチ復号は float 版を固定小数点化、`pitch_ol_fx` / `pitch_pred_linear_fit` はリンク unblock stub。 |
| `fdcng_enc_fx.c` | FD-CNG encoder 10 シンボル | `createFdCngEnc`, `deleteFdCngEnc`, `initFdCngEnc`, `configureFdCngEnc`, `resetFdCngEnc`, `FdCng_exc`, `noisy_speech_detection`。`perform_noise_estimation_enc`, `FdCng_encodeSID`, `generate_comfort_noise_enc` は stub（TODO）。 |
| `fdcng_dec_fx.c` | FD-CNG decoder 10 シンボル | `createFdCngDec`, `initFdCngDec`, `deleteFdCngDec`, `configureFdCngDec`, `ApplyFdCng`, `FdCng_decodeSID`, `generate_comfort_noise_dec`, `generate_comfort_noise_dec_hf`, `generate_masking_noise`, `noisy_speech_detection`。CNG 合成はリンク unblock stub。 |
| `acelp_core_fx.c` | ACELP core 14 シンボル | `E_ACELP_xy2_corr`, `E_ACELP_adaptive_codebook`, `E_ACELP_innovative_codebook`, `E_ACELP_weighted_code`, `E_ACELP_4tsearch`, `E_ACELP_4tsearchx`, `E_ACELP_indexing`, `E_ACELP_hh_corr`, `E_ACELP_toeplitz_mul`, `E_ACELP_conv`, `E_GAIN_closed_loop_search`, `encode_acelp_gains`, `BITS_ALLOC_config_acelp`, `Unified_weighting_fx`。相関・畳み込み・重み付けは実装。`E_ACELP_4tsearch`/`4tsearchx`/`indexing` は `evs-float-acelp` ヘルパー（float 版探索／インデクシングのラッパー）を呼ぶ。 |
| `core_enc_vad_fx.c` | Core encoder / VAD 19 シンボル | `enc_acelp_tcx_main`, `core_encode_update`, `init_coder_ace_plus`, `MDCT_selector_reset`, `InitTransientDetection`, `enc_prm_rf`, `SetModeIndex`, `analysisCldfbEncoder_fx`, `MDCT_selector`, `long_enr_fx`, `find_uv_fx`, `signal_clas_fx`, `core_acelp_tcx20_switching`, `analy_sp`, `AdjustFirstSID`, `RunTransientDetection`, `GetTCXAvgTemporalFlatnessMeasure`, `SetTCXModeInfo`, `vad_proc`。状態 init 系は機能実装、ACELP/TCX コア符号化・RF パックは stub。 |
| `dec_postfilter_fx.c` | Decoder post-filter / LPD 14 シンボル | `init_decoder_LPD_fx`, `open_decoder_LPD`, `close_decoder_LPD`, `decode_gn_lpc`, `speech_music_class`, `acelp_mode_dec`, `core_decoder_signal`, `tcx_ltp_post`, `lpd_delay_switch`, `decoder_LPD_status`, `resynch_LPD`, `lpd_get_closest_freq_arry`, `lpd_get_closest_pitch_arry`, `scale_st`。`open_decoder_LPD` は既存 FX ヘルパーだけを使用し float-only 依存を避ける。`D_ACELP_indexing` は `evs-float-acelp` ヘルパーを呼ぶ。LPD 状態機は stub。 |
| `helpers/acelp_float_wrap.c` | Float ACELP ヘルパー（`evs-float-acelp` ターゲット） | `enc_acelp.c`/`enc_acelpx.c`/`dec_acelp.c` の float 探索／インデクシング関数を自己完結オブジェクトにコンパイル。FX 側ではシンボル衝突を避けるため `evs_fx_*` にリネーム。`evs-lib-com-fx` にリンク。 |

## 3. `cmake/3gpp-evs.cmake` での主な改修

- `EVS_FX_EXTRAS_LIB_COM` に上記ヘルパーを追加（Wave 3 では `acelp_core_fx.c`, `core_enc_vad_fx.c`, `dec_postfilter_fx.c` を新規追加）。
- FX ビルド時に `evs-float-acelp` ターゲットを追加。`helpers/acelp_float_wrap.c` を float include パスでコンパイルし、`evs-lib-com-fx` に PUBLIC リンク。
- `EVS_FX_BASOP_COM_SOURCES` に `basic_math/math_32.c`, `basop_mpy.c`, `basop_com_lpc.c`, `basop_lsf_tools.c`, `basop_util.c`, `rom_basop_util.c` を追加。
- `basop_tcx_utils.c` と `lag_wind.c` を FX ビルドから除外（`BASOP_cfft` 4 引数/6 引数のシグネチャ競合＋float ヘッダ漏れのため）。
- `evs-lib-com-fx` に `/FORCE:MULTIPLE` を設定（重複 BASOP シンボルを許容）。
- 2 引数 `Mpy_32_16` を使うソースに `TELEPHONY_EVS_FX_KEEP_2ARG_MPY_NAME` を `set_property(... APPEND ...)` で付与。
- `basop_util.c` 専用に `TELEPHONY_EVS_FX_BASOP_UTIL_SHIM` を定義し、float `rom_com.h` 漏れを抑制。

## 4. ビルド手順（確立済み）

PowerShell から VS2022 x64 開発者環境を経由して実行：

```powershell
cmd /c 'call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x64 && "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --preset x64-release --fresh -DCMAKE_MAKE_PROGRAM="C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe" -DCMAKE_LINKER="C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/link.exe" -DCMAKE_AR="C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/lib.exe" -DTELEPHONY_USE_EVS_FX=ON -DTELEPHONY_USE_EVS_JBM=OFF -DTELEPHONY_EXPERIMENTAL_NETWORK=OFF'

cmd /c 'call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x64 && "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build out/build/x64-release --target TelephonyRunner --parallel 2' 2>&1 | Tee-Object -FilePath tmp/fx_link_after_<batch>.log
```

**注意**: 以前は GCC の `ld.exe`/`ar.exe` が CMake キャッシュに残り MSVC リンクが壊れた。`--fresh` と明示的 `CMAKE_LINKER`/`CMAKE_AR` で解決。

## 5. 遭遇した問題と修正

### 5.1 ビルド環境汚染（GCC リンカー混在）
- **現象**: `cmake --build` 時に `ld.exe` や `ar.exe` が見つからない、あるいは MSVC リンクで失敗。
- **原因**: 以前の configure で GCC ツールチェインがキャッシュに残っていた。
- **修正**: `--fresh` 再構成 + 明示的 MSVC `link.exe`/`lib.exe` パスを指定。

### 5.2 `Mpy_32_16` 2 引数/3 引数の競合
- **現象**: `oper_32b.h` の 3 引数マクロと `basop_mpy.c` の 2 引数実装が衝突。
- **修正**: タイプシュム `evs_fx_typedef_shim.h` で `#undef Mpy_32_16` してリネーム。2 引数を必要とするソースには `TELEPHONY_EVS_FX_KEEP_2ARG_MPY_NAME` を付与。

### 5.3 `basop_util.c` から float `rom_com.h` が漏れる
- **現象**: FX ビルド中に float 専用構造体/テーブルが参照できずコンパイルエラー。
- **修正**: `TELEPHONY_EVS_FX_BASOP_UTIL_SHIM` 定義で不要な float ヘッダブロックをスキップ。

### 5.4 `lerp_fx` の負インデックス・ステージングバグ
- **現象**: 最初の実装で境界付近の補間がずれていた。
- **修正**: サンプリング位置の計算とループ範囲を調整。

### 5.5 `Dot_productSq16HQ` の指数セマンティクス
- **現象**: レビューで `exp` が raw-normalized 規約から 31 bit ずれていると指摘。
- **修正**: `basop_extra_norm_ll_q31()` の `*exp = -shift` を `*exp = 31 - shift` に変更。

### 5.6 `BASOP_Util_Divide3232_Scale` 内の `div_s` 丸め
- **現象**: ローカル `div_s` が `+ den/2` で丸めていたため upstream と不一致。
- **修正**: 切り捨て除算に変更し、exact equality のみ `MAX_16` で飽和。

### 5.7 符号付き左シフトの UB
- **現象**: `basop_extra_l_shl()` が負数を左シフトしていた。
- **修正**: unsigned 32-bit パターンでシフトし、飽和後に符号解釈するよう変更。

### 5.8 `noisy_speech_detection` の重複定義
- **現象**: `fdcng_enc_fx.c` と `fdcng_dec_fx.c` の両方に `noisy_speech_detection` を実装したため `LNK4006` 警告。
- **修正**: エンコーダ側の定義を削除し、デコーダ側に集約。

## 6. 動作確認

### 6.1 リンク確認

```text
[260/261] Linking CXX static library TelephonyDSP.lib
[261/261] Linking CXX executable TelephonyRunner.exe
```

`LNK1120` は **0** となり、`TelephonyRunner.exe` が生成された。残存するリンク警告は `Log2_norm_lc` / `Pow2` の重複定義（`basop_util.c` と `basic_math/log2.c` / `basic_math/math_op.c`）のみで、動作に影響しない既知のもの。

### 6.2 実行確認

```powershell
./out/build/x64-debug/TelephonyRunner.exe --help
./out/build/x64-debug/TelephonyRunner.exe tmp/test_16k.wav --mode evs_native --evs-sr 16000 --evs-br 13200 --evs-bw WB
```

- `--help` は正常に表示される。
- `evs_native` モードはクラッシュせずに終了し、出力 WAV を生成する。
- 現時点では **出力 WAV は小振幅だが無音ではない**（フレーム 21120、max 467、RMS 47 程度）。
  - エンコーダは 13.2 kbps フルレートフレームを出力するまで到達。
  - デコーダも `read_indices_fx` / `evs_dec_fx` を通過して PCM を返す。
  - `E_ACELP_4tsearch` / `E_ACELP_4tsearchx` / `E_ACELP_indexing` と `D_ACELP_indexing` に決定論的パルスパターンを導入し、エンコード／デコードループを自己整合させた。
  - パルス振幅・密度を変えても出力レベルは頭打ちになるため、残りの音量不足はゲイン量子化／予測創作エネルギー `Es_pred` の側に原因があると推定された。
  - **追記**: 上記 ACELP 固定符号帳の探索／インデクシングを、float 版 `enc_acelp.c` / `enc_acelpx.c` / `dec_acelp.c` を流用した新規ヘルパー `evs-float-acelp` に置き換えた。`acelp_core_fx.c` / `dec_postfilter_fx.c` は FX 入出力を float 入出力に変換して呼び出し、Q9 コードベクトルで戻す。ビルド・リンク・smoke test は成功し、自己整合性は維持される。出力レベルは引き続きゲイン量子化側の stub が支配している。

## 7. 未解決の機能的課題（リンクは通ったが stub あり）

| 領域 | 残課題 | 影響 |
|---|---|---|
| ACELP/TCX コア符号化 | `E_ACELP_1`, `E_GAIN_closed_loop_search`, `encode_acelp_gains`, `enc_acelp_tcx_main` などが stub | `evs_native` 出力が 0 バイト、音声品質未実装 |
| ACELP 固定符号帳   | `E_ACELP_4tsearch`/`E_ACELP_4tsearchx`/`E_ACELP_indexing`、`D_ACELP_indexing` は float 版を流用したが、入出力スケーリングは近似 | 出力は自己整合するが低レベル。ゲイン量子化側が主因 |
| FD-CNG | `perform_noise_estimation_enc`, `FdCng_encodeSID`, `generate_comfort_noise_*`, `generate_masking_noise` などが stub | 快適雑音生成/SID 符号化が機能しない |
| デコーダ LPD 状態機 | `open_decoder_LPD` 以外の多くが stub | フレーム喪失時のコンシールメントなどが未実装 |
| VAD/前処理 | `vad_proc`, `MDCT_selector` などが stub | DTX/VAD 判定が固定値に近い動作 |

これらは **リンクエラー解決後の機能実装フェーズ** として別途対応する。

### 6.3 今回修正した追加課題

| 修正箇所 | 内容 | 効果 |
|---|---|---|
| `dsp/Biquad.h` | `reset()` で係数をゼロにせず、状態のみクリア。未設定フィルタは恒等フィルタになる。 | EVS_NATIVE の bypass フィルタが信号を殺さなくなった。 |
| `core_enc_vad_fx.c` | `analy_sp` を固定小数点実装（float FFT + Q 変換）。 | `speech_music_classif_fx` の `div_s(0,0)` abort を回避。 |
| `evs_api_fx.c` | デコーダ生成時に `Decoder_State_fx::bit_stream_fx` を割り当て・解放。 | `read_indices_fx` の `NULL` 書き込みクラッシュを回避。 |
| `evs_api_fx.c` | オールゼロ入力フレームをエンコード前にスキップ。 | Levinson-Durbin などの `div_s` assert 発火を回避。 |
| `dsp/EvsCodec.cpp` | 不要なフレーム毎デバッグログを削除。 | ランナー出力がクリーンに。 |
| `acelp_core_fx.c` | `E_ACELP_4tsearch`/`E_ACELP_4tsearchx`/`E_ACELP_indexing` に決定論的 + パルスパターンを実装。 | 固定符号帳がゼロにならず、デコーダと整合する。 |
| `dec_postfilter_fx.c` | `D_ACELP_indexing` をエンコーダと同じパターンに合わせる。 | エンコード／デコードループが自己整合。 |

### 6.4 ACELP 固定符号帳 stub のチューニング結果

```powershell
./out/build/x64-debug/TelephonyRunner.exe tmp/test_16k.wav --mode evs_native --evs-sr 16000 --evs-br 13200 --evs-bw WB
```

| パルス条件 | 振幅 (Q9) | 出力 max | RMS | 備考 |
|---|---|---:|---:|---|
| `i & 3 == 0` | 512 | 239 | 23.6 | 交互符号 |
| `i & 3 == 0` | 64  | 81  | 2.1 | 振幅小さすぎ |
| `i & 3 == 0` | 8   | 467 | 47.2 | 現状最良 |
| `i & 1 == 0` | 8   | 467 | 47.2 | 密度を上げても頭打ち |
| 全サンプル   | 8   | 467 | 47.2 | 密度を上げても頭打ち |

- 振幅や密度を変えても出力レベルはほぼ変わらないため、音量のボトルネックは固定符号帳のパターンそのものではなく、後段のゲイン量子化／`Es_pred` の推定値にあると考えられる。
- 決定論的 stub からさらに大きな音量を出すには、float 版 `enc_acelp.c` / `dec_acelp.c` の代数的探索／pulse indexing を fixed-point 化する必要がある。

## 8. 変更中ファイル一覧

### コミット済み（`feature/evs-fx-link-helpers`）
- `acelp_core_fx.c`
- `basic_utils_fx.c`
- `basop1616_fx.c`
- `basop_extra_fx.c`
- `cldfb_fx.c`
- `core_enc_vad_fx.c`
- `dec_postfilter_fx.c`
- `fdcng_dec_fx.c`
- `fdcng_enc_fx.c`
- `get_gain_fx.c`
- `lerp_fx.c`
- `pitch_fx.c`
- `tec_tfa_tbe_fx.c`
- `tns_base_fx.c`
- `EVS_FX_PROGRESS.md`
- `.gitignore`
- `cmake/3gpp-evs.cmake`
- `dsp/Biquad.h`
- `evs_api_fx.c`
- `dsp/EvsCodec.cpp`

### 未変更（読み取り専守）
- `external/3gpp-evs/**` — 一切編集していない。

## 9. 備考

- float EVS ビルドは既に動作しており、FX ビルドは実験的/WIP。
- 各バッチはリンクを通すことが第一目標。固定小数点の bit-exact 再現は第二目標として、レビュー時に数値的問題を修正している。
- ログは `tmp/` に蓄積。`.gitignore` で無視済み。
