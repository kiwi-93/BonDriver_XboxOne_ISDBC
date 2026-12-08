# BonDriver_XboxOne_ISDBC

[![License: GPL v2](https://img.shields.io/badge/License-GPL%20v2-blue.svg)](LICENSE)
[![WinUSB](https://img.shields.io/badge/WinUSB-enabled-brightgreen.svg)]()
[![Windows](https://img.shields.io/badge/Windows-10%20%2F%2011-orange.svg)]()

Microsoft Xbox One Digital TV Tuner（`045e:02d5`）を Windows 上の WinUSB 経由で制御し、日本のケーブルテレビ ISDB-C（トランスモジュレーション方式、64QAM・256QAM、5.274 MS/s、6 MHz 帯域）の復調と `IBonDriver` / `IBonDriver2` / `IBonDriver3` インタフェース出力を行うドライバおよび診断 CLI の実装です。

Windows user-space BonDriver (`IBonDriver` / `IBonDriver2` / `IBonDriver3`) and CLI scanner/diagnostics tool for ISDB-C (Japanese 6 MHz CATV, 5.274 MS/s, 64QAM/256QAM, TSMF, and Split-TLV) on the Microsoft Xbox One Digital TV Tuner (`045e:02d5`) via WinUSB.

---

## 概要

Linux カーネル向けパッチセット [kiwi-93/xbox-one-isdbc-dkms](https://github.com/kiwi-93/xbox-one-isdbc-dkms) の Windows 移植版です。チップセット構成や ISDB-C 向けの修正内容は、移植元の README を参照してください。

本リポジトリではその制御ロジックをユーザー空間の WinUSB 実装として移植し、`IBonDriver` / `IBonDriver2` / `IBonDriver3` DLL、診断・スキャン CLI、`libwdi` ベースの WinUSB 導入ツール一式を提供します。

> [!NOTE]
> 同梱の `install.bat` は `045e:02d5` に Windows 標準の受信トレイ `winusb.sys`（自己署名 `.cat` 付き）を割り当てます。解除時の `uninstall.bat` は既定で本プロジェクトの署名プロバイダー（`Xbox One ISDB-C Project`）で導入されたデバイスのみを対象とします。

---

## 特徴

- ISDB-C 受信対応: 64QAM・256QAM、5.274 MS/s、6 MHz 帯域の復調に対応しています。TSMF 分離（TSID / 相対 TS 番号）、拡張 TSMF 分割 TLV（`frame_type=0x02` / `PID 0x002D`）の `0x7F` 始まり MMT/TLV ストリーム再構成、生 TS パススルーを備えています。
- WinUSB ユーザー空間実装: Windows 10 / 11 標準の受信トレイ `winusb.sys` を使うため、カーネルドライバのテスト署名は不要です。Zadig などで既に WinUSB 化済みの環境でも、レジストリの `DeviceInterfaceGUIDs` を自動検出して動作します。
- 64bit / 32bit 対応と排他制御: `x64` / `x86` 両アーキテクチャの DLL を提供し、Named Pipe による自動排他制御でプロセス・スレッドをまたいで空きチューナーを確保します。
- 診断・スキャン CLI 同梱: `xbox-isdbc-scan.exe` によりデバイス状態の確認、単一周波数の選局テスト、TS / TLV ダンプ、全帯域スキャンと `.ini` 自動生成を実行できます。

---

## 構成

| ファイル / コンポーネント | 配置場所 | 説明 |
|---|---|---|
| `BonDriver_XboxOne_ISDBC.dll` | `x64/`・`x86/` | `IBonDriver` / `IBonDriver2` / `IBonDriver3` 実装 DLL です。TSMF 分離、分割 TLV の再構成、生 TS パススルー、Named Pipe による排他制御を行います。 |
| `xbox-isdbc-scan.exe` | `x64/`・`x86/` | デバイス確認、単一周波数テスト、TS / TLV ダンプ、全帯域スキャンと `.ini` 自動生成を行う CLI ツールです。 |
| `install.bat` / `uninstall.bat` + `xbox-isdbc-driver.exe` | ルート直下 | `libwdi` ベースの WinUSB ドライバ導入・解除ツールです。Windows 10 / 11 標準の受信トレイ `winusb.sys` を自己署名 `.cat` 付きで導入します。 |
| `xbox_one_tuner_winusb.inf` | ルート直下 | Windows 10 / 11 標準 WinUSB 用の `.inf` 定義ファイルです。 |
| `BonDriver_XboxOne_ISDBC.sample.ini` | ルート直下 | 設定ファイルのサンプルです（CATV C13〜C63 と TSMF の記述例を含みます）。 |
| `README.md` / `LICENSE` / `NOTICE.md` / `COPYING.LGPL-3.0` / `COPYING.GPL-3.0` | ルート直下 | 利用手順とライセンス文書一式です。 |

---

## 動作確認環境

- OS: Windows 10 / Windows 11（実機検証は Windows 11 x64 環境で実施）
- アーキテクチャ: x64 / x86（DLL・CLI・ユニットテストとも両アーキテクチャで検証済み）
- チューナー: Microsoft Xbox One Digital TV Tuner（USB ID `045e:02d5`）
- 確認済み範囲: ユニットテスト一式（TSMF/TLV 解析、FIFO USB 転送キュー、排他制御、USB 開始・停止同期、同一 RF での世代切替、スキャン分類と原子的 INI 保存、BonDriver ABI/RTTI）と、構築済み WinUSB 環境 1 台での `xbox-isdbc-scan.exe` および x64 / x86 DLL のストリーム出力を確認済みです。
- 環境依存の確認事項: コールドブートからのファームウェア転送、クリーン環境での WinUSB ドライバ新規導入・解除、長時間の連続稼働、複数台の同時運用は利用環境ごとに確認してください。

---

## 必要条件

### 1. Visual C++ ランタイム

使用するバイナリに合わせて Microsoft Visual C++ 2015–2022 再頒布可能パッケージ（x64 版または x86 版）が必要です。`BonDriver_XboxOne_ISDBC.dll` は `MSVCP140.dll` と `VCRUNTIME140.dll`、x64 版はさらに `VCRUNTIME140_1.dll` に依存します。

### 2. ファームウェア

チューナーの動作には以下の 2 つのファームウェアが必要です。リポジトリおよび配布アーカイブには同梱されないため、[LibreELEC/dvb-firmware](https://github.com/LibreELEC/dvb-firmware/tree/master/firmware) などから別途用意してください。

- `dvb-usb-dib0700-1.20.fw`（33,768 bytes、SHA-256: `74F5FFEB43767E1AF6D379D6CC2E0EFEAA54455D030BCD71D95F0F2A908C672A`）
- `dvb-demod-mn88472-02.fw`（2,012 bytes、SHA-256: `7BE4B8304B5FBF5330B7565B82A7BBC16C46850278782C639643056C2E9C6196`）

---

## セットアップ手順

### 1. WinUSB ドライバの導入

Xbox One Digital TV Tuner を PC の USB ポートに接続し、管理者権限でルート直下の `install.bat` を実行します（UAC 昇格ダイアログが表示されます）。

特定のデバイスだけを対象にする場合や現在の割り当て状態を確認する場合は、ルート直下の `xbox-isdbc-driver.exe` を直接実行できます。

```powershell
# 検出中のチューナーとプロバイダー・INF パスを確認
.\xbox-isdbc-driver.exe --status

# 特定の DeviceID だけを導入
.\xbox-isdbc-driver.exe --install --device-id "USB\VID_045E&PID_02D5\..."
```

### 2. ファームウェアの配置

別途用意した `dvb-usb-dib0700-1.20.fw` と `dvb-demod-mn88472-02.fw` を配置します。BonDriver は以下の優先順でファームウェアを検索します。

1. `BonDriver_XboxOne_ISDBC.ini` の `FirmwareDir` で指定したフォルダ
2. `BonDriver_XboxOne_ISDBC.dll` と同じフォルダ
3. `<DLL フォルダ>\firmware`

### 3. チャンネルスキャンと `.ini` の生成

`x64\` または `x86\` フォルダ内の `xbox-isdbc-scan.exe` で全帯域（VHF / CATV / UHF）をスキャンし、`BonDriver_XboxOne_ISDBC.ini` を自動生成できます。

```powershell
# 全帯域をスキャンして BonDriver_XboxOne_ISDBC.ini を生成
# チューニング空間は 地上D -> BS -> CATV -> BS4K の順に出力されます
.\xbox-isdbc-scan.exe --scan --band all --out BonDriver_XboxOne_ISDBC.ini
```

スキャン時の主な仕様は以下のとおりです。

- `--band`: 指定できる値は `vhf`、`catv`、`uhf`、`all` です（大文字・小文字は区別しません）。不正な値を指定するとエラーで終了します。
- タイムアウト: スキャン時のロック待ち `--timeout` の既定値は 1500 ms です。弱電界局や切り替わり直後の周波数で `no lock` になる場合は、スキャン時は `--timeout`（例: `--timeout 3000`）、BonDriver の通常選局時は `.ini` の `LockTimeoutMs`（例: `LockTimeoutMs = 3000`）で調整してください。
- 未検証の扱いと上書き保護: 受信中にストリームが中断した周波数や、TSMF ヘッダーを観測したものの 5 回連続一致で確定できなかった周波数は単一 TS として誤登録せず未検証扱いになります。検出件数が 0 件のときや書き込みエラー時は既存の `.ini` を上書きせず終了コード `1` を返し、1 件以上検出したときのみ一時ファイル経由で置換保存します。
- 終了コード: 全ロック周波数を検証できたときは `0`、エラーまたは 0 件で終わったときは `1`、ロックした一部の周波数でデータを受信できないなどの未検証が残ったときは `2` です。

### 4. INI 設定と BonDriver の配置

DLL と同じフォルダ（`BonDriver_XboxOne_ISDBC_0.dll` のように複製した場合は同名の `BonDriver_XboxOne_ISDBC_0.ini`）に設定ファイルを置きます。

```ini
[TuningSpace00]
Name = Sample
TSMFMode = TSID
CH000 = Sample-TS1 (0x4010), 141000, 0x4010, 0x0004, 1
```

`TSMFMode` の動作は次のとおりです。

- `OFF`: 単一 TS 搬送波や生 TS 出力時に使用します（TSMF 分離を行わずそのまま出力します）。
- `TSID`: TSMF 多重化搬送波から TSID（および任意で ONID）で分離します。`TSID = 0xFFFF` を指定すると生 TS をそのまま出力します。単一 TS 搬送波には TSMF ヘッダーが存在しないため、`OFF` または `TSID = 0xFFFF` を指定してください。
- `Relative`: 相対 TS 番号（1〜15）を直接指定して TSMF 分離を行います。
- `TLV`: 拡張 TSMF（`frame_type=2`、`PID 0x002D`）の分割 TLV を `0x7F` 始まりの MMT/TLV ストリームへ再構成して出力します。

配置と利用時のポイントは以下のとおりです。

- ファイルの配置: 利用するアプリケーションのアーキテクチャ（64bit / 32bit）に合わせて、`x64\` または `x86\` フォルダの `BonDriver_XboxOne_ISDBC.dll`、作成した `.ini`（`BonDriver_XboxOne_ISDBC.sample.ini` をベースに編集またはスキャン生成）、2 つの `.fw` を配置します。
- TLV 対応モジュールとの連携: `TSMFMode = TLV` 指定時は `0x7F` 始まりの MMT/TLV 形式へ再構成したストリームを `GetTsStream` から出力するため、TLV 入力に対応する上位モジュールやアプリケーションから利用できます。
- 複数台同時利用: `BonDriver_XboxOne_ISDBC_0.dll` と `_1.dll` のように DLL と同名 `.ini` を複製すると、`DeviceIndex = -1`（既定）でプロセス・スレッド間を含めて空きチューナーを排他確保します。

---

## 動作確認

`x64\` または `x86\` フォルダの `xbox-isdbc-scan.exe` でデバイスの検出状態と単一周波数の受信状態を確認できます。

### 1. デバイス検出の確認

```powershell
# 接続中のデバイスと WinUSB / DiB0700 の状態を確認
.\xbox-isdbc-scan.exe --list
```

### 2. 単一周波数の選局とダンプ

```powershell
# 単一周波数の選局テスト（例: 141000 kHz）
.\xbox-isdbc-scan.exe --tune 141000

# 分割 TLV (frame_type=2) のストリーム確認とダンプ保存
.\xbox-isdbc-scan.exe --tune 423000 --tsid 0xB000 --tlv --dump out.tlv
```

---

## アンインストール

### バッチファイルによる解除

ルート直下の `uninstall.bat` を実行します。既定では本プロジェクトの署名プロバイダー（`Xbox One ISDB-C Project`）で導入されたチューナーだけを対象にデバイスを削除し、ほかに利用中の機器がなければドライバーストアから該当の OEM INF も削除します。

### コマンドラインによる解除

`--device-id` は対象を特定の 1 台に限定し、`--force-all` は `045e:02d5` に割り当てられているほかのプロバイダーのドライバ全般（WinUSB に限りません）を強制解除の対象に含めます。ほかのプロバイダーの 1 台だけを強制解除したい場合は両方のオプションを併用してください。

```powershell
# 特定の DeviceID だけを解除（本プロジェクト導入分のみ）
.\xbox-isdbc-driver.exe --uninstall --device-id "USB\VID_045E&PID_02D5\..."

# 他プロバイダーのドライバも含めて 045e:02d5 全体を強制解除
.\xbox-isdbc-driver.exe --uninstall --force-all

# 特定の 1 台に限定し、他プロバイダーのドライバでも強制解除
.\xbox-isdbc-driver.exe --uninstall --device-id "USB\VID_045E&PID_02D5\..." --force-all
```

---

## ソースからのビルド

Visual Studio 2022（または Build Tools 2022、C++ x86/x64 ツールと CMake 3.24 以降）が必要です。

```powershell
# 1. x64 と x86 両方をビルド・テスト実行し out\ にステージング
.\scripts\build.ps1

# 2. 公開用の .fw なしクリーン配布フォルダを作成する場合
.\scripts\build.ps1 -Configuration Release -ExcludeFirmware -CleanReleaseDir -OutDir .\release
```

- ステージング構成: 各アーキテクチャ別のバイナリ（`BonDriver_XboxOne_ISDBC.dll` と `xbox-isdbc-scan.exe`）は `out\x64\` と `out\x86\` に、共通のサンプル INI・ライセンス文書・ドライバ導入ツール一式は `out\` 直下に配置されます。既存の `out\x64\BonDriver_XboxOne_ISDBC.ini` や `out\x86\BonDriver_XboxOne_ISDBC.ini` は再ビルド時に上書きされません。
- 公開アーカイブ向けオプション: `firmware\` に `.fw` ファイルがある環境で `-ExcludeFirmware` を指定すると `.fw` の新規コピーを行いません。`-CleanReleaseDir` と `-OutDir` を併用すると、作業用の `out\` を消さずに `.fw` が一切含まれない公開アーカイブ用ディレクトリを新規構築できます。
- `libwdi` の再リンク手順: `xbox-isdbc-driver.exe` が静的リンクする `libwdi`（v1.5.1）への変更箇所と再リンク手順は `NOTICE.md` を参照してください。

---

## ライセンス

- `src/core/`、`src/bondriver/`、`src/scanner/`: GPL-2.0（[LICENSE](LICENSE) 参照）
- `src/driver_installer/`: LGPL-3.0-or-later（`libwdi` v1.5.1 を静的リンクする独立実行ファイル。[NOTICE.md](NOTICE.md)、[COPYING.LGPL-3.0](COPYING.LGPL-3.0)、[COPYING.GPL-3.0](COPYING.GPL-3.0) 参照）
- 対応ソースコード一式: [kiwi-93/BonDriver_XboxOne_ISDBC](https://github.com/kiwi-93/BonDriver_XboxOne_ISDBC) および [Releases](https://github.com/kiwi-93/BonDriver_XboxOne_ISDBC/releases) から入手できます。

本ソフトウェアは GPL-2.0 / LGPL-3.0-or-later のもと無保証で提供されます。適用法令および各利用サービスの規約に従った範囲で利用してください。
