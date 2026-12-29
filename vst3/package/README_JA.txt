Atavachron 0.8.0 ｜ 8 系統のモジュレーションディレイ
Arcane Harmonics
Windows 64 ビット：VST3 ／ macOS：VST3・Audio Unit（アルファ版）／ Linux：VST3（アルファ版）

Atavachron は独立した 8 本のディレイラインを備えた無料のエフェクトです。
各ラインにタイム、フィードバック、レベル、パン、フィルター、モジュレーションがあり、
原音または他のラインを入力にできます。簡単なステレオエコーから、厚みのあるコーラス、
ゆっくりと消えていくアンビエントサウンドまで作れます。

■ まずは音を出す

1. DAW に挿入し、画面上部のプリセット名をクリックするか、左右の矢印で音色を選びます。
2. 値を上下または左右にドラッグして調整します。Ctrl+Z（Mac は Cmd+Z）で取り消せます。
3. プリセット名を右クリックし、Save as で保存します。
4. Host sync を押すと DAW のテンポに同期します。リズム系プリセットはそのリズムのまま、
   ユーザープリセットはディレイタイムを最も近い音価に合わせて再生します。

■ 動作環境とインストール

VST3 対応ホスト、または Mac の Audio Units 対応ホスト（Logic Pro、GarageBand など）が必要です。
インストーラーとコード署名はありません。展開したフォルダーをそのままコピーします。

Windows 10／11（64 ビット、…-win64.zip）
1. ホストを終了します。
2. Atavachron.vst3 フォルダーを次の場所にコピーします。
   C:\Program Files\Common Files\VST3\
3. ホストを起動し再スキャンします。Arcane Harmonics の Delay カテゴリーに表示されます。
削除するにはコピーしたフォルダーを削除します。プロジェクトとユーザーバンクの音色は残ります。

macOS 11 Big Sur 以降（Apple Silicon／Intel 共通、…-macos-alpha.zip）
1. ホストを終了します。
2. 必要な形式をそれぞれ次の場所にコピーします。
   Atavachron.vst3       → ~/Library/Audio/Plug-Ins/VST3/
   Atavachron.component  → ~/Library/Audio/Plug-Ins/Components/（Logic、GarageBand 用の AU）
3. Apple の公証は受けていません。配布元を確認し、ターミナルで隔離属性を一度だけ解除します。
   両方を入れた場合のコマンドです。片方しか入れていない場合は、もう片方のパスを省きます。

   xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Atavachron.vst3 ~/Library/Audio/Plug-Ins/Components/Atavachron.component

4. ホストを起動し再スキャンします。Logic ではプラグインマネージャの Reset & Rescan Selection を使います。
Mac では Ctrl の代わりに Cmd を使います。Control キーを押しながらのクリックは右クリックと同じです。

Linux（x86-64、…-linux-x86_64-alpha.tar.gz）
glibc 2.29 以降（Ubuntu 20.04、Debian 11、Fedora 30 以降など）、libX11、libcairo が必要です。
1. ホストを終了します。
2. Atavachron.vst3 を ~/.vst3/ にコピーします。全ユーザー用なら /usr/lib/vst3/ です。
3. ホストを起動し再スキャンします。
画面は X11 で表示します。Wayland 環境では XWayland 経由です。フォントは Noto を推奨します。

■ 0.8.0 の新機能と変更点（0.6.0 からの変更。0.7 は未リリース）

・Host sync：Rhythm Delay 1～5、16-Beat、マルチヘッドのテープエコーなど 16 種のリズム系音色が
  パターンを保ってホストのテンポに追従します。オフなら従来どおりです。画面でオンにすると現在の
  ディレイタイムを最も近い音価に合わせます。この操作は 1 回で取り消せます。右クリックの In time は
  タイムを音価に、Snap to grid はタップを 1/4～1/64 のグリッド（通常または 3 連）に合わせます。
  遅いテンポでメモリーを超える場合は、収まるまで音価を半分にして拍を保ちます。
  Time、Tap、Speed を右クリックすると音価または Milliseconds を選べます。
・新しい音色 38 種（一覧の 82、88～124）：広がりのあるダブルエコー、リフやリード向け、リズム、
  アンビエント、コーラス、ローター、フランジャー、往年のエコーマシン、ベース用 2 種など。
  VST3 では New Patch パラメーターで選びます。先頭の Follow Patch にすれば従来の Patch レーンが
  そのまま使えます。AU ではプラグイン画面で選びます。
・Blank は 82 から 128 に移動。旧 88～90 の Loop Sampling 1～3 は一覧から外れました。
  これらを使用していたプロジェクトやレーンは元の音で再生できます。
・全レイアウト共通の下部パネルに Expression、Macros、Patterns、Randomize、Morph、Demos、Routing を集約。
  サイズ変更用の隅にある矢印で開き、Macros でマクロに直行します。画面が広がるので操作部は隠れません。
  開閉状態とタブはプロジェクトに保存されます。
・Expression は EXP 印を付けたマクロを動かします。印をクリックすると切り替わり、プリセットごとに
  プロジェクトに保存されます。25 音色は初めから 1 個に印が付いています。Delay Time は音価指定の
  ループを 1/8、付点 1/8、1/4、付点 1/4、1/2 と段階的に、ミリ秒指定なら連続的に変化させます。
・MIDI（VST3）：プラグインに MIDI を送るだけで CC11／CC4 は Expression、CC1 は Morph、
  CC20～27 は Control 1～8 を操作します。CC70／CC71 の値 0 はファクトリー 1／ユーザー U1 を呼び出し、
  以降も表示番号は送信値より 1 大きくなります。プログラムチェンジ 0～127 はファクトリー用、
  バンク選択 CC0 を 1 にすると 0～89 が U1～U90 になります。Morph バーを右クリックすると CC1 の
  割り当てを解除できます。AU に MIDI 入力はありません。Logic では Learn でペダルを割り当てます。
・ファクトリー音色の Revert で工場出荷時の設定、テンポ、音価に戻せます。Tempo のダブルクリックで
  プリセットに保存したテンポに戻ります。
・Morph はホストからオートメーション可能です。A と B の混ざり方はレーンに従い、画面の開閉や
  バッファーサイズによらず、再生とオフライン書き出しで同じです。AU はバッファーごとに 1 値です。
  書き込み中はバー操作とスイープを記録できます。Afterhours のデモ 12 種でもすぐ試せます。
・To A／To B は 0.5、2、8 秒に加え、Host sync 時は 1、2、4、8 小節でも指定できます。
・Morph バーの右クリックで Expression moves Morph を選ぶと、かかと側が A、つま先側が B です。
  切り替えた瞬間に Morph の位置は変わりません。EXP 印の効果は休止し、それまでの音の変化は解除されます。
・別の PC でも、プロジェクトに取り込んだユーザー音色はその PC のバンクではなく保存時の名前を使います。
・新規インスタンスは Modern で開き、AU でも画面設定を保存します。名前、検索、数値欄はカーソル、
  範囲選択、Home／End に対応。バンクの同時書き込みにはロック、バックアップ、競合通知を追加しました。

■ 旧プロジェクトを開く際の注意

基本的には以前の音を再現しますが、次の動作は 0.6 から変わっています。
・未編集のリズム系音色は古いプロジェクトでも Host sync がオンなら同期します。長すぎる音価は
  切り詰めず半分にします。音価指定のループで Delay Time（C2、Expression）が中央以外なら音が変わります。
・Save as はマクロと Expression の効果を音色に反映したうえで、各操作子を 50% に戻します。
  旧 25 音色の専用ペダル（Tape Speed、Tempo、Tremolo Depth など）は EXP 印に変わりました。
  50% 以外のオートメーションでは音が異なります。例えば踏み込むとテープが速くなる代わりに遅延が長くなります。
・Morph はマクロの値を動かしません。各マクロのレーンと本体の Host sync 設定を維持します。
  Morph バーの移動とスイープは取り消しの対象外です。取り消し／やり直しは編集、両端、スイッチを戻し、
  Morph 位置は変えません。移動中の CPU 負荷は全ライン変化時の実測で約 3 割増、最大 2 倍を見込んでください。
  停止中の追加負荷はありません。
・0.8 のプロジェクトを 0.6 で開くと、Morph レーンはなく、小節は最も近い秒数になり、Expression は
  旧方式になります。新音色は編集済みのファクトリー音色として同じ音で再生されます。

■ 操作のヒント

・隣り合うラインはメモリーを共有できます。各ラインに Time、Tap、Feedback、Level、Pan、Low Cut、
  High Cut、変調の速さ・深さ・波形・位相があります。
・マップの円はパンと到達時間を表します。ドラッグで移動、Shift＋ドラッグで接続、ダブルクリックで
  オン／オフ。重なった円にマウスを置くと扇状に開き、元の位置まで点線が延びます。
・View で Modern（Sunset、Mint、Atavachron）、Expert Wide、Expert Compact、Matrix、Vintage を選択。
  Vintage はタップテンポ付きです。表示倍率は 75～200%。ヒントを非表示にでき、数値は直接入力できます。
・プリセットは実機由来 87 種と新規 38 種の計 125 種。ユーザー用 90 枠、デモ 12 種。検索、タイプ別表示、
  お気に入り、ソロ、入出力メーター、A/B 比較、取り消し／やり直しを利用できます。Mix Lock は音色を替えても
  Effect と Direct の比率を保ちます。A/B の反対側の音は保存されますが、再度開くと B 側のユーザー名は
  そのスロットのバンク上の音色名になります。
・音色に応じて名前が変わる 8 マクロは自動化できます。Expression の 50% は保存時の音です。
・Patterns は Ping Pong、Stereo Spread、Rhythmic、Golden Ratio、Cluster、Reverse Spread の 6 種。
  Randomize は値別、タップ別にロックできます。

■ ユーザーバンクと復旧

U1～U90 はすべてのプロジェクト、インスタンスで共有します。
Windows：%APPDATA%\Arcane Harmonics\Atavachron\user.bank
macOS：  ~/Library/Application Support/Arcane Harmonics/Atavachron/user.bank
Linux：  $XDG_CONFIG_HOME/Arcane Harmonics/Atavachron/user.bank
         未設定時は ~/.config/Arcane Harmonics/Atavachron/user.bank
同じ場所に user.bank.favorites（お気に入り）と user.bank.bak（直前のバンク）があります。
形式は全 OS 共通です。移行やバックアップは Atavachron フォルダー全体をコピーしてください。

初回作成時にはバックアップはありません。既存バンクの変更時に 1 世代だけ残ります。読み込み失敗時や
競合時にスロットは上書きされません。他のインスタンスで変更されていたら、現在の内容を確認するか、
Save as で編集中の音を別の場所に保存します。バックアップは自動復元されません。

1. すべてのオーディオホストと補助プロセスを終了します。
2. 現在のバンク（破損していても）とバックアップを安全な場所へコピーし、確認が終わるまで両方残します。
3. 退避したバックアップのコピーを、末尾の .bak を外した user.bank という名前で元の場所に上書きします。
4. プラグインを再度開き、複数の音色の名前と音を確認します。確認が済むまで上書き保存しないでください。
必要に応じて世代別のバックアップを別途保管してください。

■ ガイド・サポート

日本語：Atavachron-User-Guide-JA.pdf ／ 英語：Atavachron-User-Guide-EN.pdf ／ ロシア語：Atavachron-User-Guide-RU.pdf
画面と操作、テンポと音価、MIDI ペダル、オートメーション、Morph を図解しています。

Cubase、Linux 版 REAPER での使用に加え、3 OS で Steinberg の VST3 validator と pluginval、
Mac では Apple の auval で検証しています。macOS 版と Linux 版はアルファ版です。音とプリセットは
共通で、AU も VST3 とビット単位で一致しますが、実制作での長期検証はまだ十分ではありません。
不具合の際は OS、ホスト、現象をお知らせください：https://github.com/neea410-cell/atavachron/issues

Atavachron は無料です。開発支援：https://boosty.to/a_nee/donate（About のボタンと QR コードからも開けます）
利用条件は LICENSE.txt、第三者に関する表示は THIRD-PARTY-NOTICES.txt をご覧ください。

短いディレイを少しずつ違う音程と定位で重ね、ギター 1 本をアンサンブルのように響かせる
アラン・ホールズワースのライブサウンドに着想を得ました。本人およびその遺産管理者とは無関係の
独立プロジェクトであり、公式な推薦を受けたものではありません。
