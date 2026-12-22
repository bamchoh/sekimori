---
name: sekimori-scenario
description: sekimori のテストシナリオ（YAML）を作る。プロトコル・相手の機器・確かめたいことを聞き、正常系と異常系の手順を設計し、sekimori-cli で実行して通ることを確かめてから渡す。
---

# sekimori のテストシナリオを作る

sekimori（FA 通信プロトコルのテストツール）のシナリオを書く手順。シナリオは YAML で、
sekimori 自身がクライアントになって相手（組み込みサーバーか実機）に要求を送り、
応答の状態・値・時間を判定する。

**推測で書かない。** キー・関数名・エリア名・障害（fault）の結果はプロトコルごとに違う。
必ず下の「調べる」で確かめ、書いたら「実行する」で通してから渡す。

## 1. 何を作るかを決める

利用者に聞く（会話やファイルで分かっていれば聞かない）。

1. **プロトコル**: `modbus-tcp`、`fins`、`slmp`、`enip` など（一覧は手順 2 の `sekimori-cli protocols`）。
2. **試す相手（どちらが被試験機か）**
   - 被試験機が **サーバー（PLC など）** → シナリオを作る。`target` を実機に向け、`server:` は書かない。
   - 被試験機が **クライアント（HMI・上位システムなど）** → シナリオではなく **サーバーファイル**
     （`examples/server-*.yaml` の形。`listen`・`data`・`faults`・`simulate`・`links`）を作る。
     値を勝手に変える・ほかの値に連動させるのは `simulate` と `links`（手順 4 の「値を動かす」）。
     被試験機をつないで、障害を入れたときの被試験機の振る舞いを人が確かめる。
   - sekimori・プロトコルの動きの確認、デモ、手順の練習 → `target: { type: builtin }` と `server:`。
3. **確かめたいこと**: 読み書きするアドレス・タグ、期待する値、応答時間の上限、
   どの異常（無応答・遅延・例外・壊れた応答・切断など）を試すか。
   言われなければ、手順 3 の標準セットにする。
4. **実機なら接続先**: TCP/UDP は `host`・`port`、シリアルは `port`・`baud_rate`・`data_bits`・
   `parity`・`stop_bits`。プロトコル固有の局番など（Modbus の `unit`、FINS の `node` ...）。

## 2. 調べる

まず、どこに何があるかを確かめる。

- **配布の zip を展開したフォルダ**（利用者のふつうの環境。Windows）: `sekimori-cli.exe`・`README.md`・
  `README.ja.md`・`examples\` が並んでいる。ここから読む
- **リポジトリ（bamchoh/sekimori）**: ビルドして使う。
  `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build --target sekimori-cli`
  （CLI は `build/src/sekimori-cli`、Windows の Visual Studio なら `build\src\Release\sekimori-cli.exe`）
- **どちらもない**（claude.ai など、sekimori-cli を実行できない）: 利用者に README と、そのプロトコルの
  `examples/<protocol>-builtin.yaml` を添付してもらう。手順 5 の実行は利用者にしてもらい、結果を貼ってもらう

以下 `sekimori-cli` は、その環境の CLI のパスに読み替える。プロトコルの定義を出す:

```
sekimori-cli protocols            # 全プロトコル（JSON）
sekimori-cli protocols slmp       # 1 つだけ
```

（古い版で `protocols` がなければ、`sekimori-cli serve --port 8790` を起動して
`GET http://127.0.0.1:8790/api/protocols` で同じものが読める）

`protocols` の 1 件から読むもの:

| キー | 使い道 |
|---|---|
| `name` | `protocol:` に書く名前 |
| `transports`, `default_port` | `target` / `listen` の `type` とポート |
| `client_keys` / `server_keys` | シナリオ / `server:` の最上位に書けるプロトコル固有のキー（`unit`、`node`、`frame` ...） |
| `areas` | `server.data`、障害の `area`、`simulate`・`links`・`if` に書くエリア名・型・大きさ（最後のアドレス = `size - 1`） |
| `functions` | 障害と `links`（`when: request`）の `function:` に書く名前（Modbus は `request.function` にも） |
| `fault_actions` | このプロトコルで使える障害の `action`。ここにない action は書かない |

要求（`request:`）の書き方はプロトコルごとに違う。README の該当節を読む:

```
grep -n '^## \|^### \|^#### ' README.md     # 見出しを探して、その節だけ読む
Select-String '^#{2,4} ' README.md            # PowerShell なら
```

- 共通の書き方: README の「Scenarios」「How the client ends a request」「Faults」「Values that change by themselves」
  （`simulate`・`if`）「Values that follow another value」（`links`）
- プロトコルの節: Keys / Areas / Requests / サーバーが返すエラーコード / 状態の決まり方 / Faults の意味
- 雛形: `examples/<protocol>-builtin.yaml`（正常系と異常系がそろった実例）、
  ネットワーク越しは `examples/modbus-tcp-network.yaml`、サーバーファイルは `examples/server-<protocol>.yaml`、
  値の連動は `examples/links-builtin.yaml`

## 3. ケースを選ぶ

ケースの一覧（何を・どう期待するか）を先に作り、利用者に見せられる形にしておく。

### 標準セット（組み込みサーバー相手）

`server.data` に既知の値を置き、それを読む・書いて読み戻すことで正しさを確かめる。

**正常系**
- 各読み出しの関数（ワード・ビット・タグ）で既知の値を読む。`max_ms` で応答時間も見る
- 書いてから読み戻す（1 点・複数点。符号なしの型に負の数を書くとビットの並びで読める: UINT -1 → 65535）
- 境界: エリアの最後のアドレス（`size - 1`）を読み書きできる
- プロトコル固有の要求（FINS の `clock_read`、SLMP の `read_random`、ENIP の構造体 ...）
- `repeat: N` で連続した要求が毎回期待どおり

**異常系（サーバーが自分で返すもの。障害なしで起きる）**
- 終わりを超える読み出し → `exception`（コードは README のプロトコルの節）
- 知らないエリア・タグ、点数の上限超え、`raw` の未対応コマンド → `exception`

**異常系（障害で起こす）** — `fault_actions` にあるものだけ。1 つのステップに 1 つ、ステップの `faults:` に書く
- `no_response` → `timeout`。次のステップで、続けて読めることも確かめる
- `delay`（`timeout_ms` より短い）→ `ok` と `min_ms`。長い → `timeout`
- `exception`（`exception_code`）→ `exception: コード`
- `wrong_unit`・`wrong_function`・`bad_checksum`・`corrupt` → 多くは `error`
- `wrong_transaction_id` → 待っている間は読み捨てられ `timeout` のことが多い（プロトコルによる）
- `duplicate` → `ok`、さらに次のステップの値が正しい（2 つ目の応答と取り違えない）
- `split` → `ok`（分かれて届いても組み立てられる）
- `disconnect` → `error`、次のステップに `reconnect: true` を付けて読めることを確かめる
- `close_after_reply` → `ok`、次は `error`、その次に `reconnect: true`
- アドレスを絞った障害（`area` + `address: 100..109`）: 範囲外は正常、範囲に触れる要求だけ障害

**期待する結果を決めつけない。** 上の結果は目安。`truncate`・`garbage`・`corrupt` は、
壊し方によって `error`（形が合わない）にも `timeout`（フレームが終わらず待ち続ける）にもなる。
README の「How the client ends a request」とプロトコルの節の状態の決まり方から考え、実行して確かめる。

### 実機相手

障害は組み込みサーバーにしか入れられない（`server:` なしで `faults:` を書くと
`faults need the built-in server` で止まる）。実機で確かめられる異常は:
- 機器が返すエラー（範囲外のアドレス・存在しないデバイス・`raw` の未対応コマンド）
- 存在しない局番・ノード宛て → 多くは `timeout`（ゲートウェイ経由の Modbus は例外 0x0B などを返すことがある）
- 応答時間の上限（`max_ms`）、`repeat` での連続動作、`wait_ms` を挟んだ後の動作
- 書き込むアドレスは利用者に確かめる（実機の値を書き換える）。読み出しだけで済むなら読み出しだけにする

## 4. 書く

```yaml
# 何を確かめるシナリオか。1 行目に目的、2 行目に実行の仕方。
# Run: sekimori-cli run <file>.yaml
name: <protocol> - <何のテストか>
protocol: <name>
target: { type: builtin }        # 実機: { type: tcp, host: ..., port: ... } など
timeout_ms: 300                  # 障害の delay と max_ms はこれを基準に決める
# <client_keys>: ...             # unit / node / frame など

server:                          # 組み込みサーバー（実機なら書かない）
  data:
    <area>: { <address>: [<values>] }
  faults: []                     # 全ステップに効く障害（ふつうは空にして、ステップごとに書く）

steps:
  - name: <このステップで何を確かめるか>
    request: { ... }
    expect: { status: ok, values: [...], max_ms: 100 }
  - name: <異常系>
    faults: [ { action: no_response } ]
    request: { ... }
    expect: { status: timeout }
```

- `expect` に書けるのは `status`（既定 `ok`）・`exception`・`values`・`response`（hex）・`max_ms`・`min_ms` だけ
- ステップの他のキー: `name`・`request`・`faults`・`expect`・`repeat`・`wait_ms`・`reconnect`
- `name` は「何を確かめるか」が分かる文にする（例: `address past the end is an exception`）。
  書き込みと読み戻しのように 2 ステップで 1 つのことを確かめるときは、最初のステップに名前を付ける
- 値は 10 進でも `0x1234` でもよい。ビットは 0 / 1
- 異常系のあとには、回復を確かめるステップを置く（タイムアウトや切断のあとも次の要求が通る）
- コメントは英語でも日本語でもよい（利用者に合わせる）。リポジトリの `examples/` に置くなら英語

### 値を動かす（`simulate`・`links`・`if`）

組み込みサーバー（シナリオの `server:` とサーバーファイル）の値を、PLC のプログラムのように動かす。
実機相手のシナリオでは使えない。利用者の言葉から選ぶ:

| やりたいこと | 書くもの |
|---|---|
| 一定の間隔で数える・点滅する・ばらつく | `simulate`（`increment`・`decrement`・`toggle`・`random`・`sequence`） |
| 自分が N になるまで数える | `simulate` に `max: N, wrap: false` |
| ほかの値が N になるまで数える・動かす | `simulate` に `if: { address: ..., not: N }` |
| コイルやレジスタが変わったら、別の値を変える | `links`。きっかけは `when`、することは `action` |
| 条件がそろっているときだけ連動する | `links` に `if` |
| 指令ビットが自分で戻る・遅れて完了が立つ | `links` に `delay_ms` |

`links` のきっかけ（`when`。省くと `change`）:

| 確かめたい場面 | `when` |
|---|---|
| ON / OFF になった、値が変わった | `on`・`off`・`change` |
| 値が N になった・N でなくなった・N を超えた・下回った | `equals`・`not`・`above`・`below`（`from_value: N`。`on` / `off` も書ける） |
| 増えた・減った（カウンターの監視） | `increase`・`decrease` |
| 同じ値でも書かれた | `write` |
| その状態が T ミリ秒続いた（長押し） | `on`・`equals` などに `for_ms: T` |
| 変化が T ミリ秒止まった（ハートビート切れ） | `unchanged` と `for_ms: T` |
| クライアントが読んだ・書いた（読んだらクリア） | `request`（`function:` で絞れる） |
| つながった・切れた・サーバーが始まった | `connect`・`disconnect`・`start` |

`action` は `set`（`value`）・`copy` と、`simulate` と同じ 5 つ（1 回分だけ動く）。

```yaml
server:
  data:
    holding_registers: { 110: [0, 0] }
  simulate:
    # レジスタ 110 が 100 になるまで 111 を数える
    - { action: increment, address: 111, every_ms: 20, if: { address: 110, not: 100 } }
  links:
    # 運転許可（コイル 1）が ON のときだけ、起動（コイル 0）で運転中（レジスタ 100）を 1 にする
    - { when: on, from: coils, from_address: 0, action: set, address: 100, value: 1, if: { area: coils, address: 1, equals: on } }
    # 起動の回数
    - { when: on, from: coils, from_address: 0, action: increment, address: 101 }
    # 起動の 100 ms 後に、コイル 0 が自分で OFF に戻る
    - { when: on, from: coils, from_address: 0, action: set, area: coils, address: 0, value: 0, delay_ms: 100 }
```

- `from` の既定は `coils`、`area`（`if` の中も）の既定は `holding_registers`。Modbus 以外では、
  `protocols` の `areas` にある名前を**必ず書く**（タグのプロトコルはタグ名）
- ワードの中のビットは `from_bit`・`bit`（`if` の中も `bit`）。0 がいちばん下
- 遅れのない連動は、書き込みと同時に終わる。クライアントは応答のあとすぐ、変わった値を読める。
  `delay_ms`・`for_ms`・`simulate` の結果を見る前には、余裕を持たせた `wait_ms` を挟む
- `when: request` は応答を作ったあとに動く。読み出しの応答は変わる前の値で、次の読み出しから変わる
- `data:` の初期値では動かない（始まったときに動かすなら `when: start`）
- 同じ値を書いても「変化」ではない（それを拾うのは `write`）。同じきっかけを 2 回試すときは、間で元に戻す
- `if` は、きっかけが起きた時点で見る（`delay_ms` のあとではない）
- シナリオで確かめるときは、変わることに加えて、**変わらないこと**（`if` が成り立たない・`for_ms` より
  短い・OFF に戻しても回数が増えない）のステップも入れる
- `simulate` で動き続ける値は、ちょうどの値を期待しない。`if` や `wrap: false` で止めてから読むか、
  `values` を書かずに `status` だけを見る

## 5. 実行して直す

```
sekimori-cli run <file>.yaml          # 合否の一覧。終了コード 0 = 全部合格、1 = 不合格あり、2 = 読めない
sekimori-cli run <file>.yaml --json   # 要求と応答のバイト列つき
```

画面（`sekimori.exe`）で開いて「実行」しても同じ結果になる。

- 終了コード 2（`line N: unknown key ...` など）: 書き方の誤り。メッセージどおりに直す
- 不合格: `status is X, expected Y` と応答のバイト列を見て、**どちらが正しいかを考える**
  - シナリオの期待が誤り（README を読み違えた・障害の壊し方が想定と違った）→ 期待か障害を直す
  - sekimori の動きが README と違う、またはプロトコルの仕様と違う → 期待を合わせて隠さない。
    そのステップは残し、利用者に「ツールの不具合の疑い」として報告する
- 実機相手は、利用者の手元で実行してもらう（つなげない環境では、組み込みサーバーで形だけ確かめる）
- 全部合格するまでくり返す

## 6. 渡す

- 置き場所: 利用者の作業フォルダ（既定 `Documents\sekimori`）、または指定の場所。
  sekimori のリポジトリの例にするなら `examples/<protocol>-<内容>.yaml`
  （`*-builtin.yaml` / `*-network.yaml` は CI が全部実行する）
- 返事に書くこと: ファイルの場所、ケースの一覧（正常 / 異常、何を、期待する結果）、
  実行結果（何ステップ中いくつ合格）、ツールの不具合の疑いがあればその内容
- 実機向けは、書き込むアドレスと、実機で確かめていないことを明記する
