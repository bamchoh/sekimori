// Japanese messages. The key is the English template exactly as the code writes it.
#include <string_view>
#include <unordered_map>

#include "i18n.hpp"

namespace sekimori::i18n {

namespace {
const std::unordered_map<std::string_view, const char*>& catalog() {
  static const std::unordered_map<std::string_view, const char*> m{
      // general
      {"line {0}: {1}", "{0} 行目: {1}"},
      {"cancelled", "取り消しました"},
      {"use {0}", "{0} のどれかを使ってください"},
      {"step {0}", "ステップ {0}"},

      // transport
      {"closed by the other side", "相手が閉じました"},
      {"closed by this side", "こちらから閉じました"},
      {"connect timed out", "接続がタイムアウトしました"},
      {"server stopped", "サーバーを止めました"},
      {"cannot resolve host: {0}", "ホスト名を引けません: {0}"},
      {"cannot resolve host \"{0}\": {1}", "ホスト名「{0}」を引けません: {1}"},
      {"connect failed: {0}", "接続できません: {0}"},
      {"bad listen address \"{0}\": {1}", "待ち受けアドレス「{0}」が正しくありません: {1}"},
      {"cannot listen on {0}: {1}", "{0} で待ち受けられません: {1}"},
      {"cannot open UDP socket to {0}: {1}", "{0} への UDP ソケットを開けません: {1}"},
      {"cannot open serial port {0}: {1}", "シリアルポート {0} を開けません: {1}"},
      {"cannot configure serial port {0}: {1}", "シリアルポート {0} を設定できません: {1}"},

      // Modbus
      {"raw PDU is empty", "raw の PDU が空です"},
      {"{0} needs one value", "{0} には値が 1 つ要ります"},
      {"{0} needs {1} to {2} values", "{0} には値が {1}〜{2} 個要ります"},
      {"{0} cannot be built from fields; give it as raw", "{0} は項目から組み立てられません。raw で指定してください"},
      {"empty response PDU", "応答の PDU が空です"},
      {"exception response must be 2 bytes, got {0}", "例外応答は 2 バイトのはずが、{0} バイトでした"},
      {"response function code {0} does not match request {1}", "応答のファンクションコード {0} が、要求の {1} と違います"},
      {"response length {0} bytes, expected {1}", "応答の長さが {0} バイトです（{1} バイトのはず）"},
      {"byte count {0}, expected {1}", "バイト数が {0} です（{1} のはず）"},
      {"write response does not echo the request", "書き込みの応答が、要求と同じ内容を返していません"},
      {"illegal function", "不正なファンクション"},
      {"illegal data address", "不正なデータアドレス"},
      {"illegal data value", "不正なデータ値"},
      {"server device failure", "サーバー機器の障害"},
      {"acknowledge", "受付済み（処理中）"},
      {"server device busy", "サーバー機器がビジー"},
      {"memory parity error", "メモリのパリティエラー"},
      {"gateway path unavailable", "ゲートウェイの経路が使えません"},
      {"gateway target device failed to respond", "ゲートウェイの先の機器が応答しません"},
      {"exception {0}", "例外 {0}"},
      {"MBAP frame too short ({0} bytes)", "MBAP のフレームが短すぎます（{0} バイト）"},
      {"MBAP length {0} does not match frame size {1}", "MBAP の長さ {0} が、フレームの大きさ {1} と合いません"},
      {"RTU frame too short ({0} bytes)", "RTU のフレームが短すぎます（{0} バイト）"},
      {"CRC mismatch", "CRC が合いません"},
      {"incomplete frame discarded after the line went quiet: {0}", "途中で途切れたフレームを捨てました: {0}"},
      {"bad MBAP length {0}, discarded {1}", "MBAP の長さ {0} が正しくないので捨てました: {1}"},
      {"{0}, discarded {1}", "{0}。捨てました: {1}"},
      {"disconnected: {0}", "切断: {0}"},
      {"connection closed: {0}", "接続が切れました: {0}"},
      {"not connected: {0}", "つながっていません: {0}"},
      {"broadcast (no response expected)", "ブロードキャスト（応答はありません）"},
      {"no response within {0} ms", "{0} ms 以内に応答がありません"},
      {"no request is waiting; discarded", "待っている要求がないので捨てました"},
      {"transaction id {0} is not the one waited for ({1}); discarded",
       "トランザクション ID {0} は待っているもの（{1}）ではないので捨てました"},
      {"response unit id {0}, expected {1}", "応答のユニット ID が {0} です（{1} のはず）"},
      {"connected", "接続"},
      {"{0}, no response", "{0}。応答しません"},
      {"protocol id is not 0, no response", "プロトコル ID が 0 ではないので応答しません"},
      {"empty PDU, no response", "PDU が空なので応答しません"},
      {"unit {0} is not ours, no response", "ユニット {0} は自分宛てではないので応答しません"},

      // files: scenario and server
      {"{0} must be a number", "{0} は数で書いてください"},
      {"{0} must be a number, got \"{1}\"", "{0} は数で書いてください（「{1}」でした）"},
      {"{0} must be {1}..{2}", "{0} は {1}〜{2} にしてください"},
      {"{0} must be text", "{0} は文字で書いてください"},
      {"unknown key \"{0}\" (known: {1})", "知らない項目「{0}」です（使える項目: {1}）"},
      {"endpoint must be a map (type, host, port, ...)", "接続先は type・host・port などの組で書いてください"},
      {"type must be tcp, udp, serial or builtin", "type は tcp・udp・serial・builtin のどれかです"},
      {"serial needs port (COM3, /dev/ttyUSB0, ...)", "serial には port（COM3、/dev/ttyUSB0 など）が要ります"},
      {"parity must be none, odd or even", "parity は none・odd・even のどれかです"},
      {"faults must be a list", "faults はリストで書いてください"},
      {"a fault must be a map with an action", "故障は action を含む組で書いてください"},
      {"a fault needs an action", "故障には action が要ります"},
      {"unknown action \"{0}\" (delay, no_response, exception, corrupt, truncate, bad_checksum, "
       "wrong_transaction_id, wrong_unit, wrong_function, garbage, duplicate, split, disconnect, close_after_reply)",
       "知らない action「{0}」です（delay・no_response・exception・corrupt・truncate・bad_checksum・"
       "wrong_transaction_id・wrong_unit・wrong_function・garbage・duplicate・split・disconnect・close_after_reply）"},
      {"unknown function \"{0}\"", "知らないファンクション「{0}」です"},
      {"probability must be a number 0..1", "probability は 0〜1 の数で書いてください"},
      {"probability must be 0..1", "probability は 0〜1 にしてください"},
      {"data must be hex bytes (\"01 02 FF\")", "data は 16 進のバイト列（\"01 02 FF\"）で書いてください"},
      {"garbage needs data", "garbage には data が要ります"},
      {"server must be a map", "server は組で書いてください"},
      {"protocol must be modbus-tcp or modbus-rtu", "protocol は modbus-tcp か modbus-rtu です"},
      {"data must be a map of areas", "data はエリアごとの組で書いてください"},
      {"unknown area \"{0}\" (coils, discrete_inputs, holding_registers, input_registers)",
       "知らないエリア「{0}」です（coils・discrete_inputs・holding_registers・input_registers）"},
      {"{0} must map addresses to values (0: [1, 2, 3])", "{0} はアドレスと値の組で書いてください（0: [1, 2, 3]）"},
      {"values run past address 65535", "値がアドレス 65535 を超えます"},
      {"request must be a map (function, address, count / value / values) or { raw: \"hex\" }",
       "request は function・address・count / value / values の組か、{ raw: \"16 進\" } で書いてください"},
      {"raw must be hex bytes of the PDU (\"03 00 00 00 01\")", "raw は PDU の 16 進のバイト列（\"03 00 00 00 01\"）で書いてください"},
      {"request needs function (or raw)", "request には function（か raw）が要ります"},
      {"this function takes no values", "このファンクションは値を取りません"},
      {"expect must be a map", "expect は組で書いてください"},
      {"status must be ok, exception, timeout or error", "status は ok・exception・timeout・error のどれかです"},
      {"response must be hex bytes", "response は 16 進のバイト列で書いてください"},
      {"a step must be a map", "ステップは組で書いてください"},
      {"expect needs a request in the same step", "expect には同じステップに request が要ります"},
      {"a step needs request, wait_ms or reconnect", "ステップには request・wait_ms・reconnect のどれかが要ります"},
      {"a scenario must be a map (name, target, steps, ...)", "シナリオは name・target・steps などの組で書いてください"},
      {"target is missing (type: builtin, tcp, udp or serial)", "target がありません（type: builtin・tcp・udp・serial）"},
      {"server protocol differs from the scenario protocol", "server の protocol が、シナリオの protocol と違います"},
      {"steps must be a list", "steps はリストで書いてください"},
      {"faults need the built-in server (add server:)", "faults には内蔵サーバーが要ります（server: を書いてください）"},

      // running
      {"built-in server: {0}", "内蔵サーバー: {0}"},
      {"built-in server cannot listen on {0}", "内蔵サーバーは {0} で待ち受けられません"},
      {"connect did not finish", "接続が終わりませんでした"},
      {"cannot connect", "接続できません"},
      {"connected to {0}", "{0} に接続しました"},
      {"{0}: wait {1} ms", "{0}: {1} ms 待ちます"},
      {"{0}: reconnect", "{0}: 接続し直します"},
      {"reconnect failed: {0}", "接続し直せません: {0}"},
      {"the client did not finish the request", "クライアントが要求を終えませんでした"},
      {"status is {0}, expected {1}", "結果が {0} です（{1} のはず）"},
      {"status is {0}, expected {1} ({2})", "結果が {0} です（{1} のはず）: {2}"},
      {"exception code {0}, expected {1}", "例外コードが {0} です（{1} のはず）"},
      {"values [{0}], expected [{1}]", "値が [{0}] です（[{1}] のはず）"},
      {"response {0}, expected {1}", "応答が {0} です（{1} のはず）"},
      {"took {0} ms, limit {1} ms", "{0} ms かかりました（上限 {1} ms）"},
      {"took {0} ms, at least {1} ms expected", "{0} ms で返りました（{1} ms 以上のはず）"},
      {"Scenario: {0}", "シナリオ: {0}"},
      {"PASSED: {0}/{1} steps passed", "合格: {0}/{1} ステップ"},
      {"FAILED: {0}/{1} steps passed", "不合格: {0}/{1} ステップが合格"},
      {"the server cannot listen on \"{0}\" (tcp, udp or serial)", "サーバーは「{0}」で待ち受けられません（tcp・udp・serial）"},
      {"{0} server listening on {1}", "{0} のサーバーが {1} で待ち受けています"},
      {"fault rules replaced ({0})", "故障の設定を置き換えました（{0} 件）"},

      // command line
      {"unexpected argument: {0}", "知らない引数です: {0}"},
      {"cannot read {0}", "{0} を読めません"},
      {"{0} needs a value", "{0} には値が要ります"},
      {"--http must be HOST:PORT", "--http は「ホスト:ポート」で書いてください"},
      {"UI:        {0}", "画面:           {0}"},
      {"workspace: {0}", "ワークスペース: {0}"},
      {"Press Ctrl+C to stop.", "Ctrl+C で止まります。"},
      {"stopping", "止めています"},
      {"unknown command: {0}", "知らないコマンドです: {0}"},

      // HTTP API
      {"the server is not running", "サーバーが動いていません"},
      {"no such endpoint: {0} {1}", "そのような API はありません: {0} {1}"},
      {"the path must be inside the workspace", "パスはワークスペースの中にしてください"},
      {"no such file: {0}", "ファイルがありません: {0}"},
      {"cannot create folder: {0}", "フォルダを作れません: {0}"},
      {"cannot write {0}", "{0} に書けません"},
      {"cannot save {0}", "{0} を保存できません"},
  };
  return m;
}
}  // namespace

const char* japanese(std::string_view en) {
  const auto& m = catalog();
  auto it = m.find(en);
  return it == m.end() ? nullptr : it->second;
}

}  // namespace sekimori::i18n
