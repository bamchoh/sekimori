# sekimori（関守）

FA 向けの通信プロトコルのテストツールです。機器にクライアントとしてつなぐことも、機器の代わりにサーバーになることもできます。サーバーはわざと異常にふるまえます。応答を遅らせる、応答しない、フレームを壊す、エラーコードを返す、接続を切る、などです。YAML のシナリオに「送るもの」と「返ってくるべきもの」を書き、ステップごとに合否を出します。正常系も異常系も同じ形で試せます。

[English](README.md)

## いまの状態

M5 です。中核、Modbus TCP / RTU、故障注入、合否を出すシナリオ、コマンドライン、画面のウィンドウがあります。画面では、シナリオとサーバーの設定ファイルをフォーム（または YAML）で編集し、実行して結果をその場で見られます。内蔵サーバーの値と故障の設定は、動かしたまま画面で見て変えられます。内蔵サーバーは、値を自分で動かせます（数え上げるカウンター、点滅するビット、ゆらぐ読み取り値など。設定は `simulate:`）。止めても値を残せます（`persist:`）。メッセージと画面は日本語と英語を切り替えられます。プロトコルは共通のインターフェースに沿って足せます。Modbus のようなレジスタ型も、EtherNet/IP のようなタグ型も同じ形で扱います（手順は [docs/adding-a-protocol.md](docs/adding-a-protocol.md)、英語）。プロトコルを足すのは、このあとです。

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
  - `--server` を付けると、テストする機器（クライアント）がつなぎに来る内蔵のサーバーを起動します。サーバーの設定ファイルのほか、シナリオも渡せます（シナリオの `server:` を、`target` の先で待ち受けます。`target` が `builtin` なら 127.0.0.1:502）。画面の「サーバーとして起動」も同じです。
  - ウィンドウの裏で、HTTP API を 127.0.0.1 の空いているポートで受けます。ウィンドウだけが使います。ほかのアドレスでは待ち受けません。
  - `SEKIMORI_DEVTOOLS=1` で開発者ツールを開けます。
- `sekimori-cli.exe run` はシナリオを実行して合否を出します。すべてのステップが合格したときだけ終了コードが 0 なので、CI でも使えます。`--json` を付けると、送受信のバイト列を含む結果を JSON で出します。

シナリオの書き方、故障の種類、クライアントが要求を終える条件は [README.md](README.md) にあります。例は `examples/` にあります。
