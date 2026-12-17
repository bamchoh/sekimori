# sekimori（関守）

FA 向けの通信プロトコルのテストツールです。機器にクライアントとしてつなぐことも、機器の代わりにサーバーになることもできます。サーバーはわざと異常にふるまえます。応答を遅らせる、応答しない、フレームを壊す、エラーコードを返す、接続を切る、などです。YAML のシナリオに「送るもの」と「返ってくるべきもの」を書き、ステップごとに合否を出します。正常系も異常系も同じ形で試せます。

[English](README.md)

## いまの状態

M5 です。中核、Modbus TCP / RTU / ASCII、FINS（UDP / TCP）、SLMP（3E / 4E、TCP / UDP）、EtherNet/IP（エクスプリシットメッセージ、Logix のタグ）、KEYENCE KV（上位リンク、TCP / UDP）、パナソニックの MEWTOCOL-COM（TCP / UDP / シリアル）、横河電機の FA-M3 のパソコンリンク（TCP / UDP / シリアル）、オムロンの Host Link（C モードと FINS、シリアル / TCP / UDP）、三菱電機の MC プロトコルのシリアル版（4C / 3C / 2C / 1C、シリアル / TCP / UDP）と 1E フレーム（TCP / UDP）、オムロンの CompoWay/F（シリアル / TCP / UDP）、故障注入、合否を出すシナリオ、コマンドライン、画面のウィンドウがあります。画面では、シナリオとサーバーの設定ファイルをフォーム（または YAML）で編集し、実行して結果をその場で見られます。内蔵サーバーの値と故障の設定は、動かしたまま画面で見て変えられます。内蔵サーバーは、値を自分で動かせます（数え上げるカウンター、点滅するビット、ゆらぐ読み取り値など。設定は `simulate:`）。値は、サーバーが動いている間だけ保たれます。メッセージと画面は日本語と英語を切り替えられます。プロトコルは共通のインターフェースに沿って足せます。Modbus のようなレジスタ型も、EtherNet/IP のようなタグ型も同じ形で扱います（`python3 tools/new_protocol.py 名前 "表示名"` で、動くひな形から始められます。手順は [docs/adding-a-protocol.md](docs/adding-a-protocol.md)、英語）。

動くのは Windows だけです。ウィンドウの中は WebView2（Microsoft Edge WebView2 ランタイム）で描きます。Windows 10 / 11 は Windows Update で入っています。入っていなければ、Microsoft のページから入れてください。

## ビルド

Windows、CMake 3.20 以上、Visual Studio 2022（MSVC）、Node.js 20 以上が要ります（`web/` の画面を npm で 1 つの HTML にして、プログラムに入れるため）。Node.js なしでビルドするときは、ほかで作った画面を `-DSEKIMORI_WEB_HTML=index.html のパス` で渡します。ライブラリ（asio・yaml-cpp・nlohmann/json・doctest・webview）は、入っていなければ CMake の構成のときにダウンロードします。

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

できるのは `build/src/Release/` の `sekimori.exe`（ウィンドウ）と `sekimori-cli.exe`（コマンドライン）です。

中核と `sekimori-cli` は Linux でもビルドできます。CI がテストをサニタイザー付きで流すためだけに使っています。

## 使い方

```
sekimori.exe [--workspace フォルダ] [--server サーバー.yaml] [--lang ja|en]
sekimori-cli.exe run <シナリオ.yaml> [--json] [--verbose]
```

言語の既定は環境変数 `SEKIMORI_LANG`、なければ OS の言語です。ウィンドウにも切り替えのボタンがあります。

- `sekimori.exe` はウィンドウを開きます。ファイルはワークスペースのフォルダ（既定は `ドキュメント\sekimori`。なければ作ります）から読み、そこに保存します。PC のほかの場所のファイルを開くことと、保存することもできます。
  - `--server` を付けると、テストする機器（クライアント）がつなぎに来る内蔵のサーバーを起動します。サーバーの設定ファイルのほか、シナリオも渡せます（シナリオの `server:` を、`target` の先で待ち受けます。`target` が `builtin` なら 127.0.0.1:502）。画面の「サーバーとして起動」も同じです。ほかの PC から Modbus TCP のサーバーとしてつなぎたいときは、「新規サーバー」（0.0.0.0:502 で待ち受けます）を押して「サーバーとして起動」を押し、Windows ファイアウォールの確認で許可してください。サーバーの設定ファイルは「実行」ではなく「サーバーとして起動」で動かします（「実行」はシナリオ用です）。画面は、新しいサーバーの設定を開いた状態で始まります。待ち受け・接続先の「種類」は、そのプロトコルで使えるものだけが出ます（Modbus TCP は TCP・UDP、Modbus RTU と ASCII はシリアルと、シリアルゲートウェイ経由の TCP・UDP、FINS は UDP・TCP、SLMP・MC 1E・KEYENCE KV は TCP・UDP、MEWTOCOL と FA-M3 は TCP・UDP・シリアル、オムロンの Host Link・MC プロトコル（シリアル）・CompoWay/F はシリアルと、シリアルゲートウェイ経由の TCP・UDP、EtherNet/IP は TCP）。入力欄も種類に合わせて変わります。
  - ウィンドウの裏で、HTTP API を 127.0.0.1 の空いているポートで受けます。ウィンドウだけが使います。ほかのアドレスでは待ち受けません。
  - `SEKIMORI_DEVTOOLS=1` で開発者ツールを開けます。
- `sekimori-cli.exe run` はシナリオを実行して合否を出します。すべてのステップが合格したときだけ終了コードが 0 なので、CI でも使えます。`--json` を付けると、送受信のバイト列を含む結果を JSON で出します。

故障は、ファンクション・ユニットのほか、エリアとアドレスでも対象を絞れます（`area: holding_registers, address: 100..109` なら、40101〜40110 のどれかを読み書きする要求だけ）。シナリオの書き方、故障の種類、クライアントが要求を終える条件は [README.md](README.md) にあります。例は `examples/` にあります。

FINS（`protocol: fins`）は、オムロンの FINS を UDP（FINS/UDP）か TCP（FINS/TCP）で話します。既定のポートは 9600 です。エリアは `CIO`・`WR`・`HR`・`AR`・`DM`・`E0`（各 65536 ワード）と、タイマ・カウンタの現在値 `TIM`・`CNT` です。要求は `{ read: DM100, count: 3 }`、`{ write: CIO0.01, value: 1 }`、`{ read_multiple: [DM100, CIO0.02] }` のように書きます。終了コードが 0 でない応答は `exception` になり、`expect: { exception: 0x1104 }` で確かめられます。故障の `exception_code` は終了コードとして返します。詳しくは [README.md](README.md) の「FINS」にあります。例は `examples/fins-builtin.yaml` です。

SLMP（`protocol: slmp`）は、三菱電機の SLMP（MC プロトコルの 3E・4E フレーム、バイナリコードと ASCII コード）を TCP か UDP で話します。既定のポートは 5007 です。サーバーはどちらのフレームにも、どちらのコードにも応答します（要求と同じコードで返します）。クライアントは `frame: 3e`（既定）か `4e`、`code: binary`（既定）か `ascii` で送ります。ASCII コードは MELSEC-Q / L のデバイスの形（サブコマンド 0000 / 0001）だけで、デバイスコードは 2 文字（`D*`、`ZR`）、番号は 6 桁です。デバイス（D・W・R・ZR・M・X・Y・B など）が、それぞれ 1 つのエリアです。要求は `{ read: D100, count: 3 }`、`{ write: X1E, values: [1, 1] }`、`{ read_random: [D0, M16], dwords: [D10] }` のように書きます。終了コードが 0 でない応答は `exception` になります（`expect: { exception: 0xC056 }`）。詳しくは [README.md](README.md) の「SLMP」にあります。例は `examples/slmp-builtin.yaml` と `examples/slmp-ascii-builtin.yaml` です。

Modbus ASCII（`protocol: modbus-ascii`）は、`:` で始まり CR LF で終わる 16 進の文字のフレームで、LRC で確かめます。フレームの途中に `:` が来たら、そこから新しいフレームとして受け直します（途中で切れたほうは捨てます）。終わりの来ないフレームは `timeout` になります。RTU と同じく、ユニット 0 はブロードキャストで、サーバーは処理しますが応答しません。ASCII のシリアルは 7 ビット・偶数パリティのことが多いので、接続先で `data_bits: 7, parity: even` を指定してください。例は `examples/modbus-ascii-builtin.yaml` です。

EtherNet/IP（`protocol: enip`）は、EtherNet/IP のエクスプリシットメッセージで、Logix（ControlLogix / CompactLogix）のタグのサービスを TCP で話します。既定のポートは 44818 です。I/O 通信（UDP 2222）はありません。タグはサーバーの設定ファイルで `tags: { Speed: REAL, Counts: "DINT[10]", Message: STRING, Pump: Motor, Program:Main.Step: INT }` のように宣言し、1 つのタグが 1 つのエリアです。CompactLogix のように見えるよう、次のものにも応答します（pycomm3 と pylogix で確かめました。実機とは比べていません）。構造体（UDT）は `types: { Motor: { Speed: REAL, Run: BOOL, Name: STRING } }` のように書き、Logix と同じ並びで置き、テンプレート（クラス 0x6C）で形を返します。構造体の値はメンバーごとのエリア（`Pump.Speed` など）になります。STRING は Logix の ASCIISTRING82 です。BOOL の配列は 32 個ずつ DWORD で読み書きします。整数のビット（`Counts[0].3`）は Read Modify Write（0x4E）で書けます。Identity は既定で 1769-L33ER（リビジョン 32.11）として応答し、`identity:` で置き換えるコントローラーの値に変えられます。要求は `{ read: "Counts[3]", count: 2 }`、`{ write: Speed, value: 1.5 }`、`{ identity: true }` のように書きます。一般ステータスが 0 でない応答は `exception` になります（`expect: { exception: 5 }`）。タグの一覧（シンボルの一覧）にも応答するので、pycomm3 や pylogix からつないでタグを読み書きできます（`tools/interop_pycomm3.py` と `tools/interop_pylogix.py` で確かめます）。詳しくは [README.md](README.md) の「EtherNet/IP」にあります。例は `examples/enip-builtin.yaml` と `examples/server-enip.yaml` です。動いているサーバーの「値」タブには、全部のタグが名前・型・値の一覧で出ます（配列は開くと要素が並びます）。値を押すと書き換えられます。

KEYENCE KV（`protocol: keyence-kv`）は、キーエンスの KV シリーズの上位リンク（ホストリンク）のコマンドを TCP か UDP で話します。既定のポートは 8501 です。要求は CR で、応答は CR LF で終わる文字の行です。コマンドは `RD`・`RDS`・`WR`・`WRS`・`ST`・`RS`・`STS`・`RSS`・`?K`・`?M`・`?E`・`ER` で、データ形式は `.U`・`.S`・`.D`・`.L`・`.H` です。デバイス（DM・EM・FM・ZF・W・TM・CM・VM・Z と、リレーの R・MR・LR・CR・B・VB）が、それぞれ 1 つのエリアです。リレーの番号は「チャネル + 2 桁のビット」です（`R1015` はチャネル 10 のビット 15）。要求は `{ read: DM100, count: 3, format: S }`、`{ write: DM100, value: 5 }`、`{ set: R1000 }`、`{ command: "?K" }` のように書きます。`E0`〜`E9` の応答は `exception` になります（E4 なら `expect: { exception: 4 }`）。`?K` の応答（形式コード）はサーバーの `model_code` で変えられます（既定は KV-8000 の `55`。実機とは比べていません）。詳しくは [README.md](README.md) の「KEYENCE KV」にあります。例は `examples/keyence-kv-builtin.yaml` と `examples/server-keyence-kv.yaml` です。

MEWTOCOL（`protocol: mewtocol`）は、パナソニックの FP シリーズの MEWTOCOL-COM を TCP（既定のポートは 9094）・UDP・シリアルで話します。コマンドは `%`、局番（2 桁）、`#`、本文、BCC（それより前の文字すべての XOR。16 進 2 桁。コマンドは `**` でもかまいません）、CR です（`%01#RDD0040000401` BCC CR に `%01$RD64000000` BCC CR が返ります）。コマンドは RCS・RCP・RCC・WCS・WCP・WCC・RD・WD・RT で、ワードは 16 進 4 桁を下位バイトから並べます。デバイス（接点の X・Y・R・L・T・C と、データの DT・LD・FL）が、それぞれ 1 つのエリアです。X・Y・R・L の番号は「10 進のワード + 16 進 1 桁のビット」です（`R10F` はワード 10 のビット 15）。`WR10` のように書くと、接点のワード（R100〜R10F）を読み書きします。要求は `{ read: DT100, count: 3 }`、`{ read: [R0, X1F, T5] }`、`{ write: { R0: 1, Y5: 0 } }`、`{ command: status }` のように書きます。エラーの応答（`!`）は `exception` になります（`expect: { exception: 0x61 }`）。局番は、クライアントは `unit`（既定 1）、サーバーは `unit` の局番（指定しなければどれでも）と `EE` に応答し、`FF` は処理して応答しません。複数フレームの応答（`&`）・インデックスレジスタ・タイマとカウンタの設定値と経過値には対応していません。RT の応答の並びは資料の欄の一覧から作ったもので、実機とは比べていません。詳しくは [README.md](README.md) の「Panasonic MEWTOCOL」にあります。例は `examples/mewtocol-builtin.yaml` と `examples/server-mewtocol.yaml` です。

FA-M3（`protocol: fa-m3`）は、横河電機の FA-M3 のパソコンリンクコマンド（ASCII）を、イーサネット（TCP か UDP、既定のポートは 12289）かシリアル（`frame: serial`）で話します。イーサネットでは、コマンドは `0`、CPU 番号、コマンドとパラメーターで、CR LF で終わります（`01WRDD00001,02`）。応答は `1`、CPU 番号、`OK` とデータ（`11OK0064F0A5`）か、`ER`、EC1、EC2 です。シリアルでは、STX、局番（`station`）、CPU 番号、応答待ち時間、コマンド、サムチェック（`checksum: true` のとき）、ETX、CR（`cr: false` で付けません）の形です。コマンドは BRD・BWR・WRD・WWR・BRR・BRW・WRR・WRW です。デバイスは名前と番号を 6 文字で書きます（`D00001`、`TP0001`）。ビットの X・Y・I・E・L・M・TU・CU と、ワードの D・B・R・W・Z・V・TP・TS・CP・CS が、それぞれ 1 つのエリアです（番号 1 がアドレス 0）。要求は `{ read: D00001, count: 3 }`、`{ read: [D00001, TP0001] }`、`{ write: { D00001: 5 } }` のように書きます。`ER` の応答は `exception` になります（`expect: { exception: 3 }`）。コマンドと例は横河電機のマニュアル（IM 34M06P41-01E）、フレームとサムチェックはパソコンリンクモジュールのマニュアルで確かめました。イーサネットでのエラー応答の形と EC2、行の終わり（CR LF）は、実機とは比べていません。バイナリコードには対応していません。詳しくは [README.md](README.md) の「Yokogawa FA-M3」にあります。例は `examples/fa-m3-builtin.yaml`、`examples/fa-m3-serial-builtin.yaml`、`examples/server-fa-m3.yaml` です。

オムロンの Host Link（`protocol: omron-hostlink`）は、SYSMAC WAY の C モードのコマンドと、FINS のコマンド（ヘッダー `FA`）を、文字のフレームでシリアル（またはシリアルゲートウェイ経由の TCP・UDP、既定のポートは 9600）で話します。どちらも FINS のエリア（CIO・WR・HR・AR・DM・TIM・CNT・E0）を読み書きするので、C モードで書いた値を FINS で読めます。C モードのフレームは `@`、号機番号（2 桁、`unit`）、ヘッダー（2 文字）、テキスト、FCS（`@` からの文字の XOR、16 進 2 桁）、`*`、CR です。ヘッダーは RR/WR（CIO）、RL/WL（LR = CIO 1000〜1199）、RH/WH（HR）、RJ/WJ（AR）、RD/WD（DM）、RC/WC（タイマの現在値）、TS（テスト）です。30 ワードを超える読み出しの応答は分けて送られ、クライアントは CR を送って続きを受け取ります。FINS は `@`、号機番号、`FA`、応答待ち時間、FINS のフレーム（16 進）、FCS、`*`、CR の形で、ヘッダー 10 バイトの形と短い形（ICF DA2 SA2 SID）の両方を受け付けます。クライアントは短い形で送ります。要求は `{ read: DM100, count: 3 }`、`{ write: DM100, values: [1, 2] }`、`{ test: "ABC" }`、`{ raw: "RD00000001" }`、`{ fins: { read: DM100, count: 3 } }`（中は `protocol: fins` の要求）のように書きます。C モードの終了コードと FINS の終了コードは `exception` になります。C モードのコマンドと終了コードはオムロンのマニュアル、FINS のフレームは実機とのやりとりの例で確かめました。C モードと短い形の FINS は実機とは比べていません。詳しくは [README.md](README.md) の「Omron Host Link」にあります。例は `examples/omron-hostlink-builtin.yaml`、`examples/server-omron-hostlink.yaml` です。

三菱電機の MC プロトコルのシリアル版（`protocol: mc-serial`）は、シリアルコミュニケーションユニット（C24）や計算機リンクの 4C・3C・2C・1C フレームを、シリアル（またはシリアルゲートウェイ経由の TCP・UDP。決まったポートはなく、既定は 5008）で話します。デバイスとコマンドは `protocol: slmp` と同じで、要求も同じ書き方です。形式 4（ASCII、`format: 4`、既定）は `ENQ`、先頭部、本文、サムチェック、`CR LF` で、応答は `STX`〜`ETX`（データあり）、`ACK`（データなし）、`NAK` とエラーコード（異常）です。サムチェックの有無は `sum_check: on` / `off` です。フレームは `mc_frame` で選び、4C は `F8` と 7 項目のアクセス経路、3C は `F9` と局番・ネットワーク番号・PC 番号・自局番、2C は `FB` と局番・自局番、1C は局番と PC 番号です（`station`・`network`・`pc`）。4C・3C・2C の本文は SLMP の ASCII の形、1C の本文は `BR`・`BW`・`WR`・`WW`、ウェイト、5 文字のデバイス（`D0100`）、点数（16 進 2 桁）です。形式 5（バイナリ、4C だけ、`format: 5`）は `DLE STX`〜`DLE ETX` の形です。サーバーは、要求が来たフレームと形式で応答します。`{ text: "04010000D*0001000001" }` で先頭部のあとをそのまま送れます。エラーコードは `exception` になります（QnA は 4 桁、1C は 2 桁）。形式 5 の例はマニュアル、1C のフレームは公開されているクライアントで確かめました。3C・2C のフレーム ID、2C の本文、1C のエラーコード、実機とのやりとりは確かめていません。形式 1・2・3 には対応していません。詳しくは [README.md](README.md) の「Mitsubishi MC protocol (serial)」にあります。例は `examples/mc-serial-builtin.yaml`、`examples/server-mc-serial.yaml` です。

MC プロトコルの 1E フレーム（`protocol: mc-1e`）は、A 互換の 1E フレーム（AJ71E71・QJ71E71・FX3U-ENET）を TCP か UDP（決まったポートはなく、既定は 5000）で話します。デバイスは SLMP のうち 1E で指定できるもの（X・Y・M・L・S・B・F・D・W・R・TN・TS・CN・CS）です。バイナリコード（`code: binary`、既定）は、サブヘッダー、PC 番号（`pc`、既定 255）、監視タイマ、先頭デバイス（番号 4 バイトとデバイスコード 2 バイト。コードは名前の文字で、D は 4420）、点数（`00` は 256）、`00`、データの順です。応答は、サブヘッダー + 80、終了コード（00 が正常。5B のあとには異常コード）、データです。ASCII コード（`code: ascii`）は各バイトを 16 進 2 文字にしたもので、デバイスはコード（4 文字）のあとに番号（8 文字）、ビットのデータは 1 点 1 文字です。サブヘッダーは 00〜05（一括読み出し・一括書き込み・テスト）、13・14（リモート RUN・STOP）、15（形名）、16（折り返し）です。サーバーは、要求が来たコードで応答します。要求は SLMP と同じ書き方のうち 1E にあるもの、`{ remote: run }`、`{ raw: "..." }`（要求の全体）です。終了コードは `exception` になります。FX3U-ENET のマニュアルの一括読み出しの例（バイナリと ASCII）とデバイスコードで確かめました。サーバーの終了コード、形名のコード、折り返しの形、実機とのやりとりは確かめていません。詳しくは [README.md](README.md) の「Mitsubishi MC protocol 1E frame」にあります。例は `examples/mc-1e-builtin.yaml`、`examples/server-mc-1e.yaml` です。

オムロンの CompoWay/F（`protocol: compoway-f`）は、温調器（E5CN・E5AN など）やパネルメーターなどのコンポの通信プロトコルで、シリアル（またはシリアルゲートウェイ経由の TCP・UDP、既定のポートは 2001）で話します。サーバーはコンポの役をし、エリアは `C0`（読み出しだけ）・`C1`・`C3`（それぞれ 65536 個のダブルワード）です。コマンドは `STX`、号機番号（10 進 2 桁、`node`）、サブアドレス `00`、SID `0`、MRC SRC、データ、`ETX`、BCC（号機番号から `ETX` までの XOR）で、応答は終了コード、MRC SRC、MRES SRES（`0000` が正常）、データの順です。`0101`（変数エリアの読み出し）、`0102`（書き込み）、`0503`（機種の読み出し）、`0601`（状態の読み出し）、`0801`（エコーバック）、`3005`（動作指令）に応答します。変数種別 `C0`・`C1`・`C3` は 1 つ 8 桁、`80`・`81`・`83` は同じエリアの下位ワード（4 桁）です。要求は `{ read: "C1:0003", count: 2 }`、`{ write: "C1:0003", values: [250, -5] }`、`{ command: read_attributes }`、`{ echoback: "TEXT" }`、`{ operation: "0100" }`、`{ raw: "0101C00000000001" }` のように書きます。終了コードと応答コードは `exception` になります。フレームの形、BCC の例、終了コード、応答コードは E5AN / E5EN の通信マニュアルで確かめました。`0503`・`0601` の応答の形、パラメーターの番地、実機とのやりとりは確かめていません。詳しくは [README.md](README.md) の「Omron CompoWay/F」にあります。例は `examples/compoway-f-builtin.yaml`、`examples/server-compoway-f.yaml` です。
