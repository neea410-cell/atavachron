# Atavachron

[English](README.md) · **日本語** ｜ [ユーザーガイド（PDF・29ページ）](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) · [アルゴリズム解説](docs/ALGORITHMS_JA.md)

> **日本語ドキュメント 0.8.0a** — プラグイン本体は 0.8.0 のままです。日本語版 PDF はプラグイン本体と別にダウンロードできます。

**8 系統のモジュレーションディレイ** ｜ Arcane Harmonics

[最新版をダウンロード](https://github.com/neea410-cell/atavachron/releases/latest) · Windows 64 ビット版（VST3）／ macOS 版（VST3・AU、アルファ版）／ Linux x86-64 版（VST3、アルファ版）

![Atavachron の Modern 画面](vst3/docs/guide/images/modern-atavachron.png)

Atavachron は、8 本のディレイラインを自由に組み合わせられる無料のプラグインです。各ラインのタイム、フィードバック、レベル、パン、フィルター、モジュレーションを個別に調整し、原音だけでなく別のラインからも信号を受け取れます。シンプルなステレオエコーから、音が幾重にも重なるコーラス、リズミカルな反復、余韻の長いアンビエントサウンドまで、これひとつで作れます。

エンジンは Yamaha UD-Stomp の 8 バンドディレイを、取扱説明書と同系統の実機の測定結果に基づいて独自に実装したものです。

## 主な機能

- 各ラインにディレイタイム、タップ位置、フィードバック、レベル、パン、ローカット、ハイカット、モジュレーション（速さ・深さ・波形・同期）、極性を装備。隣り合うラインでメモリーを共有し、長いディレイも作れます。
- タイム、タップ位置、モジュレーションの速さを音価で指定。プリセットまたは DAW のテンポを使用できます。**Host sync** でリズム系プリセットを DAW に同期し、**In time** と **Snap to grid** で任意の音色を音価やグリッドに合わせられます。
- 5 種類の画面。反射音の位置を直接動かせる **Modern**、全パラメーターを見渡せる **Expert Wide** と **Expert Compact**、明るい **Matrix**、ペダル風の **Vintage**。
- ファクトリープリセット 125 種（オリジナル機由来 87 種、新規 38 種）、デモ 12 種、ユーザー用 90 スロット。ブラウザーには検索、タイプ別表示、お気に入り機能があります。
- A/B 比較、履歴付きの取り消しとやり直し、Mix Lock、ソロ、入出力メーター。
- 8 個のマクロと、選んだマクロをまとめて動かす Expression。パターン生成、ロック付きランダマイズ、2 つの音色を滑らかに行き来する Morph。
- VST3 の MIDI 入力は割り当て済み。CC11 または CC4 で Expression、CC1 で Morph、CC20～27 でマクロを操作。CC70／CC71 またはプログラムチェンジ（CC0 でバンク選択）で音色を切り替えます。CC1 の割り当ては Morph バーの右クリックで解除できます。
- ステレオ入出力。レイテンシーはゼロ。任意のサンプルレートに対応します。

## ダウンロードとインストール

[Releases](https://github.com/neea410-cell/atavachron/releases) からお使いの OS 用のアーカイブを入手し、DAW を終了して展開します。インストーラーはありません。

> [!NOTE]
> **macOS 版と Linux 版はアルファ版です。** 音とプリセットは Windows 版と共通で、各 OS 上でオーディオ、プロジェクト、画面の自動テストに合格しています。Mac では Apple の `auval` にも合格しています。0.8.0 では Logic Pro と Ableton Live での動作、Apple Silicon 搭載機の Bitwig Studio 6 と Reason 14 での読み込みがユーザーから報告されています。開発側には Mac の実機がなく、Linux での実使用は 0.5.0 を REAPER で試した段階です。長時間の制作環境での検証はまだ十分ではありません。プロジェクトのコピーを残し、お使いの OS、DAW、動作状況を [Issues](https://github.com/neea410-cell/atavachron/issues) にお寄せください。

### Windows 10／11（64 ビット）

`Atavachron-<version>-win64.zip` 内の `Atavachron.vst3` **フォルダーごと** `C:\Program Files\Common Files\VST3\` にコピーします。DAW で再スキャンすると、Arcane Harmonics の Delay カテゴリーに表示されます。

### macOS 11 以降（アルファ版）

`Atavachron-<version>-macos-alpha.zip` は Apple Silicon と Intel 共通です。

| 形式 | コピーするもの | コピー先 |
|---|---|---|
| VST3 | `Atavachron.vst3` | `~/Library/Audio/Plug-Ins/VST3/` |
| Audio Unit（Logic Pro、GarageBand など） | `Atavachron.component` | `~/Library/Audio/Plug-Ins/Components/` |

Apple の公証は受けていません。配布元を確認してから、ターミナルでインストールしたプラグインの隔離属性を一度だけ解除します。両方を入れた場合の例です。片方だけなら、使わない方のパスは省いてください。

```sh
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Atavachron.vst3 ~/Library/Audio/Plug-Ins/Components/Atavachron.component
```

DAW で再スキャンします。AU の出力は VST3 とビット単位で一致しますが、AU の Morph オートメーションはホストからバッファーごとに 1 値だけ届くため、その単位で変化します。Mac では Ctrl の代わりに Cmd を使います。

### Linux（アルファ版）

`Atavachron-<version>-linux-x86_64-alpha.tar.gz` 内の `Atavachron.vst3` を `~/.vst3/` にコピーし、再スキャンします。x86-64、glibc 2.29 以降（Ubuntu 20.04、Debian 11、Fedora 30 以降など）、libX11、libcairo が必要です。

## プリセットのバックアップ

U1～U90 は、同じユーザーのすべてのプロジェクトとインスタンスで 1 つのバンクを共有します。

- Windows：`%APPDATA%\Arcane Harmonics\Atavachron\user.bank`
- macOS：`~/Library/Application Support/Arcane Harmonics/Atavachron/user.bank`
- Linux：`$XDG_CONFIG_HOME/Arcane Harmonics/Atavachron/user.bank`（未設定時は `~/.config/Arcane Harmonics/Atavachron/user.bank`）

同じ場所に `user.bank.favorites`（お気に入り）と `user.bank.bak`（直前のバンク）があります。バックアップや別の OS への移行には `Atavachron` フォルダー全体をコピーします。バンクを置き換えるときは必ずホストをすべて終了してください。

## ドキュメント

- [ユーザーガイド（PDF・29ページ）](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) — 目次から全 19 章に移動できます。
- [日本語ユーザーガイド（HTML ソース）](vst3/docs/guide/guide_ja.html) — リポジトリを展開し、画像とスタイルシートを同じ構成のままブラウザーで開いてください。配布用 PDF の作成方法は下記を参照してください。
- [配布版の説明・変更点・バンクの復旧手順](vst3/package/README_JA.txt)
- [エンジンとプラグインの仕組み](docs/ALGORITHMS_JA.md)（[英語](docs/ALGORITHMS.md)・[ロシア語](docs/ALGORITHMS_RU.md)）
- [バージョンごとの変更履歴](CHANGELOG.md)

## 音の仕組み

UD-Stomp の取扱説明書から分かるのは、FEEDBACK が 10 なら反復が続く、LEVEL が 10 なら原音と同じ大きさ、両フィルターとも 10 で 1 kHz といった基準点です。その間の特性は、同じ 8 バンドディレイと操作系を備えた Yamaha MagicStomp で測定しました。実機とエンジンにテスト信号を通し、同じスクリプトで両方の録音を解析したところ、測定レポートの比較対象 116 行のうち差があったのは 3 行でした。[測定条件と数式](docs/ALGORITHMS_JA.md)も公開しています。

UD-Stomp は「1 台に 8 本のディレイラインを」というアラン・ホールズワースの要望から生まれ、2002 年に発売され、2004 年に生産を終了しました（[開発の経緯](https://blog.line6.com/2020/12/16/allan-holdsworths-baby-the-story-of-the-yamaha-ud-stomp-delay/)）。44.1 kHz、20 ビットのコンバーター、8 本で共有する 5.9 秒のメモリーは当時のペダルとして先進的でした。後に本人がライブで使った MagicStomp も測定すると、つまみの特性には再現性があり、フィルターを切った反復は理想的なデジタルディレイと一致しました。今でも色あせない音で、8 本を相互に接続できる構成はソフトウェアでも珍しいものです。

```text
input L+R / 2 --EFFECT LEVEL--+--> every line whose source is IN
                              |
one line (or one GROUP of neighbouring lines sharing a delay memory):

  arriving --INPUT--(+)--> HIGH CUT --> LOW CUT --> soft limit --> [ delay memory, TIME long ] --+
                     ^                                               |            |             |
                     +------------------- FEEDBACK <-----------------+ at TIME    |             |
                                                                                  v at TAP % of TIME,
                                                                                    one tap per line
                                                       PHASE --> LEVEL --> PAN --> wet mix L / R

  what the line passes to a line that listens to it = arriving + its tap at its LEVEL

wet mix --output gate--(+)--> output gain --> soft ceiling --> output L / R
                        ^
input L / R --DIRECT LEVEL, DIRECT PAN
```

- **メモリー**（[第 3 節](docs/ALGORITHMS_JA.md#sec-3)）：実機の 1 バンドあたり 32,768 サンプル（44.1 kHz）を時間に換算。サンプルレートにかかわらず 1 本で最大 696 ms、8 本で約 5.9 秒です。
- **タップ**（[第 4 節](docs/ALGORITHMS_JA.md#sec-4)）：固定時は整数位置を読み、FEEDBACK 10 でも劣化しません。移動時は 4 点 3 次エルミート補間を使い、変調を小数部だけに加えて 10 万分の 1 サンプルの精度を保ちます。
- **フィルター**（[第 6 節](docs/ALGORITHMS_JA.md#sec-6)）：帰還ループ内に台形積分による 1 次フィルターを配置。実機は正接の代わりに $`\pi f/44100`$ を使うため、実際の折点は $`\tfrac{44100}{\pi}\arctan\tfrac{\pi f}{44100}`$ です。どのサンプルレートでもこの位置とハイカットの固定 −3 dB シェルフを再現します。
- **変調**（[第 7 節](docs/ALGORITHMS_JA.md#sec-7)）：速さの刻みは $`44100/2^{20}`$ Hz。深さは聴こえる遅延時間に比例し、遅延ゼロにはなりません。のこぎり波は周期の 1/32 を使って戻ります。
- **接続**（[第 8 節](docs/ALGORITHMS_JA.md#sec-8)）：各ラインは受け取った信号に LEVEL 適用後のタップを加えて次へ送ります。候補 24 通りのうち実測に合ったのはこれだけでした。依存順に処理するため、8 段直列でもブロック遅延は増えません。
- **レベル**（[第 9 節](docs/ALGORITHMS_JA.md#sec-9)）：つまみは実機同様 0～255 に切り捨て、実測カーブを使用。LEVEL 5.0 は半分ではなく −16 dB。パンはバランス方式です。
- **平滑化**（[第 10 節](docs/ALGORITHMS_JA.md#sec-10)）：最小ステップ付きの 1 次応答で目標値に正確に到達します。バイパス時は入力とビット単位で一致します。
- **実装**（[第 12 節](docs/ALGORITHMS_JA.md#sec-12)）：SDK に依存せず Steinberg の C API で VST3 を実装。オーディオスレッドは待機もメモリー確保もせず、取り消しには状態全体を保存します。画面は Windows で Win32 と Direct2D、Mac で NSView と CoreGraphics、Linux で X11 と Cairo を使い、後二者は実行時に読み込みます。共通 UI フレームワークは使いません。Mac の AU は同じバイナリー内に小さな VST3 ホストを持ちます。
- **検証**（[第 14 節](docs/ALGORITHMS_JA.md#sec-14)）：エンジンのテストはペダルのファームウェア側にあり、本リポジトリには含みません。コンパイル時検査、独立した Python モデルとの比較（インパルス応答の差は $`10^{-7}`$ 以内）、PC 版のビット一致、意図的な不具合 193 件すべての検出を行いました。本リポジトリの `vst3_check` は音声、状態、画面を約 500 項目で検査します。各リリースは 3 OS で Steinberg の validator と pluginval、Mac では `auval` にも合格しています。

## ビルド

64 ビット版 Windows 10／11、Windows PowerShell、Git が必要です。[Zig 0.17.1](https://ziglang.org/download/) の x86_64-windows 版をリポジトリ直下の `toolchain\` に展開します。

```powershell
powershell -ExecutionPolicy Bypass -File vst3\build.ps1            # Windows 版をビルド
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Check     # ビルド後に vst3_check を実行
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Validate  # さらに Steinberg の validator と pluginval で検証
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Linux     # Linux 版もビルド
```

Windows 版の出力先は `vst3\build\Atavachron.vst3`、Linux 版は `vst3\build\linux` です。Linux 版も Windows 上の同じ Zig でビルドし、`-Linux` に `-Check` または `-Validate` を併用すると WSL（Ubuntu 24.04、Xvfb、Cairo、フォント）で検査します。Mac 版は macOS 用の同じバージョンの Zig と `vst3/build_mac.sh` を使い、`.github/workflows/macos.yml` が GitHub の Apple Silicon 機と Intel 機でビルドと検査を実行します。

`vst3_check` はプラグインを読み込み、音を通し、画面を開いてクリックし、画素、保存状態、出力音声を検査する小さなホストです。外部の検証ツールは初回実行時に取得します。

日本語ガイドだけを PDF にするには、Microsoft Edge のある Windows で次を実行します。

```powershell
powershell -ExecutionPolicy Bypass -File vst3\docs\guide\build_guide.ps1 -Language ja
```

## ライセンス

ソースコードは閲覧のために公開しており、すべての権利を留保します。[ソースのライセンス](LICENSE)をご覧ください。ビルド済みプラグインは[別の利用条件](vst3/package/LICENSE.txt)の下で無料です。`reference/vst3_c_api` の Steinberg VST3 C API ヘッダーには固有のライセンスが適用されます。

## お問い合わせ・開発支援

Arcane Harmonics は Peter N Kabanov のプロジェクトです。ご質問や不具合報告は [Issues](https://github.com/neea410-cell/atavachron/issues) へ。KVR Audio でのユーザー名は TyKKaH です。Atavachron は無料です。気に入っていただけたら [Boosty](https://boosty.to/a_nee/donate) から開発をご支援いただけます。

---

アラン・ホールズワースがライブで使った多声的なディレイサウンドに着想を得ています。本プロジェクトは本人およびその遺産管理者とは無関係で、公式な推薦を受けたものではありません。Yamaha、UD-Stomp、MagicStomp はヤマハ株式会社の商標です。VST は Steinberg Media Technologies GmbH の登録商標です。本プロジェクトは両社とは関係ありません。
