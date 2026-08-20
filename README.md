# Raspberry Pi Pico + MCP2518FD CAN FD通信テスト

Raspberry Pi Pico（Earle Philhowerコア）とMCP2518FDを最大3組使い、FreeRTOS上でCAN FD通信、簡易時刻同期、64 byte要求/応答のRTTを確認するPlatformIOプロジェクトです。通常FDでは全Picoへ同じ`unified`ファームを書き込み、Pico固有IDからCAN IDと時刻マスターを自動決定できます。

## クイックスタート

1. 下記「配線構成」のとおり2～3ノードを組み、CANH、CANL、GNDを接続する。
2. バス両端の2ノードだけに120 Ω終端を置き、中間ノードの終端を外す。
3. 電源OFFでCANH-CANL間が約60 Ωであることを確認する。
4. Picoを1台ずつUSB接続して、全台へ同じ統一ファームを書き込む。

   ```powershell
   pio run -e unified -t upload
   ```

   3台とも同じコマンドと同じUF2を使用します。追加の役割ストラップや書込み時のA/B/C指定は不要です。従来の`nodeA`/`nodeB`/`nodeC`環境は、役割を固定する診断用途として残しています。

5. `pio device list`で各ノードのCOMポートを調べ、全ノードを起動してシリアルモニタを開く。

   ```powershell
   pio device monitor --port COM11 --baud 115200
   pio device monitor --port COM12 --baud 115200
   ```

   `COM11`と`COM12`は実際のポート名へ置き換えてください。

Node Aに`RX id=0x202`または`0x203`、Node B/Cに他ノードIDと`SYNC offset=...`が継続して表示されれば成功です。2ノード試験ではNode Cを省略できます。

## 部品一覧

### 1ノードあたり

| 部品 | 数量 | 備考 |
|---|---:|---|
| Raspberry Pi Pico | 1 | RP2040、3.3 V系 |
| MCP2518FD | 1 | 外付け発振子は不要。Picoから4 MHzを供給 |
| SN65HVD230トランシーバモジュール | 1 | 動作確認済み: WCMCU-230 |
| 100 nFセラミックコンデンサ | 1 | MCP2518FDのVDD直近 |
| 1 µFコンデンサ | 1 | MCP2518FDのVDD直近 |
| 120 Ω終端抵抗 | 1 | WCMCU-230に実装済みなら追加不要 |
| USBケーブルまたは3.3 V電源 | 1 | Picoへの給電・書き込み用 |

2ノード試験では上記を2組、3ノード試験では3組用意し、全ノードのCANH/CANL/GNDを共有します。

## 仕様

### 通信設定

| 項目 | 設定 |
|---|---|
| MCU | Raspberry Pi Pico / RP2040 |
| Arduinoコア | Earle Philhower Arduino-Pico |
| OS | FreeRTOS SMP（Arduino-Pico同梱版） |
| CANタスク | Core 0固定、通常10 ms周期、RTT試験1 ms周期、stack depth 1024 |
| CANコントローラ | MCP2518FD |
| MCP入力クロック | Pico GP21 GPOUT（12 MHz XOSCを3分周）= 4 MHz |
| MCPシステムクロック | 40 MHz（4 MHz入力を内蔵PLLで10逓倍） |
| CANモード | Normal CAN FD |
| Arbitration/Data bitrate | 500 kbps / 500 kbps |
| Bit Rate Switching | なし（`DataBitRateFactor::x1`） |
| 送信ソフトウェアFIFO | 4フレーム |
| 受信ソフトウェアFIFO | 16フレーム |
| シリアル速度 | 115200 bps |

SN65HVD230はCAN FD専用品ではありませんが、BRSなしの500 kbpsでは実機通信を確認済みです。高速なデータ相を使う場合はCAN FD対応トランシーバへ交換してください。

### ノードとCAN ID

| ファーム | データID | 識別情報 | 時刻同期役割 |
|---|---:|---|---|
| `unified` | `0x200`〜`0x5FF` | Pico 64 bit固有IDのFNV-1a hash下位10 bit | 起動時は全台候補、peer受信後は最小固有IDの1台だけがマスター |
| `nodeA`系 | `0x201` | ビルド時固定 | 時刻マスター |
| `nodeB`系 | `0x202` | ビルド時固定 | 時刻フォロワ |
| `nodeC`系 | `0x203` | ビルド時固定 | 時刻フォロワ |

`unified`は64 byteデータpayloadのbyte 8〜15へPico固有IDを格納します。10 bit hashが別Picoと衝突した場合は`idCollision=1`と`Invalid`を記録するため、別の固定環境へ切り替えて回避できます。全台が起動直後にSYNC候補となるため一時的に複数のSYNCが出ますが、最初のpeerデータ交換後は固有IDが最小の1台へ集約されます。

各ノードは500 msごとに64バイトのCAN FD試験フレームを送信します。先頭4バイトは送信成功回数`uint32_t`、残りは未使用です。`NodeState`は最後に受信した他ノード1台分だけを保持するため、通常3ノード表示ではB/C別の履歴を同時保持しません。

### 簡易時刻同期

Node Aは1秒ごとに次のSYNCフレームを送信します。

| 項目 | 値 |
|---|---|
| CAN ID | `0x100` |
| DLC | 8バイト |
| Payload | 送信直前の`clock_now_us()`（`uint64_t`、little-endian） |
| 受信時刻 | MCP2518FDのINT割り込み入口で取得 |
| 補正 | `master_tx_us + kSyncPathDelayUs - local_rx_us` |

これは動作確認用の片方向同期です。往復遅延推定、クロックドリフト補正、slew補正は行いません。固定遅延は`kSyncPathDelayUs`で実機校正できます。

各Picoの`time_us_64()`はそれぞれの起動を基準に進むため、2台を同時に電源ONしない場合は、起動時刻の差が`SYNC offset`に現れます。`kSyncPathDelayUs = 0`では、表示されるoffsetに起動時刻差、CANの送信遅延、INT割り込み時刻の差が含まれます。値がほぼ一定なら通信と同期は安定しています。

### 3ノードFD RTT試験

`nodeA-fd-latency`、`nodeB-fd-latency`、`nodeC-fd-latency`を各Picoへ書き込むと、64 byte、500 kbps、BRSなしの要求/応答RTTを測定します。

| CAN ID | 送信元 | 送信先 | Payload |
|---:|---|---|---|
| `0x110` | Node A | Node B/C | byte 0～3: sequence、byte 8～15: `clock_now_us()`[us] |
| `0x111` | Node B | Node A | 要求payload 64 byteの複製 |
| `0x112` | Node C | Node A | 要求payload 64 byteの複製 |

Node Aは100 msごとに要求し、Node B/Cは1 msポーリングで受信して即時応答します。RTTの開始はNode Aが`canbus_send()`を呼ぶ直前、終了はNode Aが応答のINT割り込みへ入った時点です。この値にはNode Aの送信FIFO待ち、CAN伝送、Node B/Cの最大約1 msポーリング待ち、応答生成・送信、Node Aの受信受付が含まれ、物理的なSOF間だけの時間ではありません。

`drop=0`はローカル送信FIFOが全フレームを受理したことだけを示します。現在はsequence別の応答照合、重複排除、timeoutを実装していないため、`drop=0`や`req`/`resp`の瞬間値だけで通信欠落ゼロとは判定できません。

### ビルド環境

主要設定は[platformio.ini](platformio.ini)にあります。

```ini
[pico]
platform = https://github.com/maxgerhardt/platform-raspberrypi.git
board = pico
framework = arduino
board_build.core = earlephilhower
lib_deps = pierremolinaro/ACAN2517FD@^2.1.16
monitor_speed = 115200

[env:nodeA]
platform = ${pico.platform}
board = ${pico.board}
framework = ${pico.framework}
```

ACAN2517FDは`DataBitRateFactor::x1`を正しく扱える2.1.16以降を使用します。`upload_port`は固定せず、picotoolの自動検出に任せています。

| PlatformIO環境 | 対象 | 備考 |
|---|---|---|
| `unified` | Raspberry Pi Pico | 固有IDでCAN IDと時刻マスターを自動決定する通常FD統一ファーム |
| `nodeA` | Raspberry Pi Pico | `monitor_port = COM11` |
| `nodeB` | Raspberry Pi Pico | `monitor_port = COM12` |
| `nodeC` | Raspberry Pi Pico | Node C通常FD、1 msポーリング受信 |
| `nodeA-simple` | Raspberry Pi Pico | FreeRTOS専用タスクを使わないNode A診断 |
| `nodeA-classic` | Raspberry Pi Pico | Node A、Classic CAN 125 kbps |
| `nodeB-poll` / `nodeB-rx-only` | Raspberry Pi Pico | INTを使わないNode B診断、後者は送信停止 |
| `nodeB-classic` / `nodeB-classic-rx-only` | Raspberry Pi Pico | Node B、Classic CAN 125 kbps診断 |
| `nodeC-classic` | Raspberry Pi Pico | Node C、Classic CAN 125 kbps診断 |
| `nodeA-fd-latency` | Raspberry Pi Pico | 3ノードRTT要求とB/C別統計 |
| `nodeB-fd-latency` / `nodeC-fd-latency` | Raspberry Pi Pico | 3ノードRTT応答 |
| `loopback` / `external-loopback` | Raspberry Pi Pico | MCP内部/外部loopback診断 |
| `native` | PC | fake bus/clockを使うノードロジックとE2EのUnityテスト |

通常の3ノード試験では同じ`unified`を全Picoへ書き込みます。`nodeA`/`nodeB`/`nodeC`系は役割をビルド時に固定する切り分けや専用診断で使用します。

## ソフトウェア構成

### ディレクトリと責務

```text
src/main.cpp                     NodeState構築、FreeRTOSタスク生成、各層の接続
src/canlink/CanBus.h             HW非依存のCanFrame型とCAN関数宣言
src/canlink/CanBus_mcp2518.cpp  MCP2518FD、SPI、ISR、CanFrame変換
src/canlink/CanBus_fake.cpp     native用の固定長RX/TXリングとCAN診断
src/clock/Clock.h                64ビット単調増加時刻の関数宣言
src/clock/Clock_rp2040.cpp      time_us_64()を使う実機時計
src/clock/Clock_fake.cpp        nativeテストから手動で進める仮想時計
src/logic/                       NodeState、周期送信、受信処理、簡易時刻同期
src/hw/                          Pico固有ID取得、CAN ID生成、シリアル出力
test/test_node_logic/            HWを使わないNodeStateのnativeテスト
```

`main.cpp`は配線層です。`taskNode()`はCore 0で通常10 ms、RTT試験1 msごとに起床し、ビルドモードに応じて通常ノード処理、loopback、RTT要求/応答のいずれかを1周期実行します。

### レイヤー分離

```mermaid
flowchart TB
    subgraph APP["配線・実行層"]
        MAIN["main.cpp<br/>setup / taskNode / processNodeCycle"]
    end

    subgraph LOGIC["純ロジック層（nativeテスト対象）"]
        NODE["CanTestNode<br/>NodeState / RX処理 / 周期TX / 時刻補正"]
    end

    subgraph PORTS["HW非依存の境界"]
        CAN_API["CanBus.h<br/>CanFrame / init / receive / send"]
        CLOCK_API["Clock.h<br/>clock_now_us"]
    end

    subgraph ADAPTERS["実機アダプター層"]
        CAN_MCP["CanBus_mcp2518.cpp<br/>MCP2518FD / SPI / ISR"]
        CLOCK_RP["Clock_rp2040.cpp<br/>time_us_64"]
        BOARD["BoardHw.cpp<br/>Pico unique ID / Serial"]
    end

    subgraph FAKES["nativeアダプター層"]
        CAN_FAKE["CanBus_fake.cpp<br/>RX注入 / TX取得 / 診断"]
        CLOCK_FAKE["Clock_fake.cpp<br/>仮想時刻"]
    end

    MAIN --> NODE
    MAIN --> CAN_API
    MAIN --> CLOCK_API
    MAIN --> BOARD
    NODE --> CAN_API
    CAN_MCP -. 実装 .-> CAN_API
    CAN_MCP --> CLOCK_API
    CLOCK_RP -. 実装 .-> CLOCK_API
    CAN_FAKE -. 実装 .-> CAN_API
    CLOCK_FAKE -. 実装 .-> CLOCK_API
    BOARD --> NODE
    BOARD --> CLOCK_API
```

`logic`はArduino、FreeRTOS、SPI、MCP2518FDへ依存しません。native環境では`CanBus_fake.cpp`と`Clock_fake.cpp`をリンクし、受信注入から状態更新、周期処理、送信フレーム取得までを実機と同じ関数形でE2Eテストします。実機環境ではPlatformIOの`build_src_filter`でfake実装を除外します。

受信データはstandard CAN FD・BRSなし・期待ID/DLCだけを状態へ反映し、未知IDは無視します。データは最終成功から1.5秒、SYNCは3秒でvalidityを解除します。CAN層は`busOff`、`busOffCount`、`rxOverflowCount`、`txDropCount`に加え、発振器、割り込み、FIFO、filter、bus diagnostic、device IDのMCP2518FDレジスタ生値を`CanBusStatus`として返します。

### モジュール依存関係

矢印は「呼び出し元または利用側 → 依存先」を表します。

```mermaid
flowchart LR
    MAIN["main.cpp"] --> FREERTOS["FreeRTOS"]
    MAIN --> ARDUINO["Arduino-Pico"]
    MAIN --> NODE["CanTestNode"]
    MAIN --> CAN_API["CanBus.h"]
    MAIN --> CLOCK_API["Clock.h"]
    MAIN --> BOARD["BoardHw"]

    NODE --> CAN_API
    BOARD --> NODE
    BOARD --> CLOCK_API
    BOARD --> ARDUINO

    CAN_MCP["CanBus_mcp2518"] --> CAN_API
    CAN_MCP --> CLOCK_API
    CAN_MCP --> ACAN["ACAN2517FD 2.1.16"]
    CAN_MCP --> ARDUINO
    CAN_MCP --> SPI["Arduino SPI"]
    CAN_MCP --> PICO_SDK["Pico SDK clocks / sync"]

    CLOCK_RP["Clock_rp2040"] --> CLOCK_API
    CLOCK_RP --> PICO_TIME["Pico SDK time_us_64"]

    CAN_FAKE["CanBus_fake"] --> CAN_API
    CLOCK_FAKE["Clock_fake"] --> CLOCK_API
    TEST["Unity native test"] --> NODE
    TEST --> CAN_FAKE
    TEST --> CLOCK_FAKE
```

### 外部依存

| 依存 | 用途 | 導入元 |
|---|---|---|
| maxgerhardt PlatformIO RP2040 platform | Pico向けツールチェーンとArduino-Pico統合 | `platformio.ini`の`platform` |
| Earle Philhower Arduino-Pico | RP2040 Arduinoコア、FreeRTOS、SPI、Pico SDK連携 | PlatformIOの`framework = arduino` |
| FreeRTOS | Core 0固定CANタスクと10 ms周期実行 | Arduino-Pico同梱。`FreeRTOS.h`の使用で有効化 |
| ACAN2517FD 2.1.16 | MCP2518FD初期化、送受信FIFO、割り込み処理 | `platformio.ini`の`lib_deps` |
| Pico SDK | 4 MHz GPOUT、割り込み保護、64ビット時刻 | Arduino-Pico経由 |
| Unity | `CanTestNode`のnativeテスト | PlatformIOの`test_framework = unity` |

ビルドとテストは次のコマンドで確認できます。

```powershell
pio run -e nodeA -e nodeB
pio test -e native
```

## 配線構成

```text
Pico                 MCP2518FD              SN65HVD230
 GP2  SCK  --------> SCK
 GP3  MOSI --------> SDI
 GP4  MISO <-------- SDO
 GP5       --------> nCS
 GP6       <-------- INT
 GP21 4MHz --------> OSC1
                      TXCAN --------------> D / TXD
                      RXCAN <-------------- R / RXD
 3V3/GND ----------- VDD/VSS               VCC/GND
                                               |
                                          CANH/CANL/GND
                                               |
                                          もう一方のノード
```

### Pico ↔ MCP2518FD

| Pico | 向き | MCP2518FD | 備考 |
|---|:---:|---|---|
| GP2 | → | SCK | SPI0 SCK |
| GP3 | → | SDI | SPI0 MOSI |
| GP4 | ← | SDO | SPI0 MISO |
| GP5 | → | nCS | GPIOによるCS |
| GP6 | ← | INT | 現在の設定ではpush-pull出力 |
| GP21 | → | OSC1 | 12 MHz XOSCを3分周した4 MHz、OSC2は未接続 |
| 3V3 | — | VDD | 100 nF + 1 µFでデカップリング |
| GND | — | VSS | 共通GND |

CLKO/SOF、INT0、INT1は未接続です。

### MCP2518FD ↔ SN65HVD230

| MCP2518FD | 向き | SN65HVD230 |
|---|:---:|---|
| TXCAN | → | D / TXD（IC 1番ピン） |
| RXCAN | ← | R / RXD（IC 4番ピン） |

同じ信号名同士を接続します。UARTのようにTX/RXをクロスさせません。

### CANバス

- CANH同士、CANL同士、GND同士を接続する。
- バス両端だけに120 Ω終端を入れる。2ノード構成では各ノードに1個ずつ。
- 3ノード以上では中間ノードの終端を外す。
- 通常運用は全Picoへ同じ`unified`を書き込み、役割選択用の追加配線は行わない。
- `unified`のCAN IDと時刻マスターはPico固有IDから自動決定され、起動ログへIDとUIDを表示する。
- `nodeA`/`nodeB`/`nodeC`環境では役割をビルド時固定するため、ストラップ状態を役割選択へ使用しない。

## 注意点

### 初期化順序

次の順序を変えないでください。

```text
4 MHzクロック開始 → 5 ms待機 → SPIピン設定 → SPI.begin() → can.begin()
```

- MCP2518FDはクロックがないとレジスタ読み書き検証に失敗するため、GP21のGPOUTを`can.begin()`より先に開始する。
- `SPI.setSCK/setTX/setRX`は`SPI.begin()`より先に実行する。
- GP21は`clock_gpio_init()`で12 MHz XOSCを3分周し、4 MHzを出力する。GP21はGPOUT0用途として使用するため、他の機能と競合させないこと。
- MCP2518FDは内部PLLを有効にし、4 MHz入力を10逓倍した40 MHzでビットタイミングを生成する。
- ライブラリはISR内でSPI通信するため、SPI0を他デバイスと共有しない。

### WCMCU-230

- VCCは3.3 V。5 Vを接続しない。
- RSピンはGNDへ直結する。抵抗を介すとスルーレート制限がかかる。
- 表裏のシルクが食い違う個体があるため、D/RはICの1番/4番ピンとの導通で確認する。
- モジュール内蔵終端の有無を電源OFF時の抵抗測定で確認する。

### 書き込みとシリアルモニタ

- `while (!Serial)`は使用していないため、USB未接続でも起動できる。
- 書き込み対象のシリアルモニタは閉じる。WindowsでCOMポートを掴んだままだとアップロードに失敗する。
- `upload_port`を固定しない。Picoはリセットや抜き差しでCOM番号が変わることがある。

### 動作確認

問題を切り分ける場合は、コードを直接変更せず次のPlatformIO環境を順に使用します。

1. `loopback`でSPIとMCP2518FD内部経路を確認する。
2. `external-loopback`でTXCAN/RXCANとトランシーバ手前までを確認する。
3. `nodeA-classic`と`nodeB-classic`でClassic CAN 125 kbpsのACKと配線を確認する。
4. `nodeA`、`nodeB`、必要なら`nodeC`へ戻してNormal CAN FDを確認する。

ExternalLoopBackのままでは自分のIDを受信します。通常動作では必ず相手のIDを受信していることを確認してください。

### FreeRTOS実行上の注意

- `setup()`でCANを初期化してから、以後の送受信をCore 0固定のCANタスクへ集約している。MCP2518FD割り込みも同じCore 0で処理する。
- CANタスクは周期待機後に`processNodeCycle()`を呼ぶだけとし、1周期分の入出力処理を分離している。
- CANタスクは`vTaskDelayUntil()`で通常10 ms、RTT試験1 msごとに起床する。周期送信の判定にはRTOS tickではなく64ビットの`clock_now_us()`を使う。
- `clock_now_us()`の実機実装はRP2040の`time_us_64()`を使う。32ビットの`micros()`と異なり約71.6分では周回しない。
- ACAN2517FDのSPIと内部FIFOを他タスクやCore 1から直接触らない。
- `NodeState`はCANタスクだけが更新する。他タスクへ値を渡す必要が出た時点で深さ1のFreeRTOSキューを追加する。
- RXの個別ログはレート制限し、CAN診断、MCPレジスタ生値、データ/SYNC鮮度は1秒周期のサマリで出力する。
- レイヤーとnativeテストの詳細は「ソフトウェア構成」を参照する。

### 現在の制限

- SYNCの送信時刻は`tryToSend()`直前であり、調停待ちと送信時間を含む。
- 受信時刻は直近のINT割り込み時刻を1個だけ保持する。高負荷で複数フレームが滞留する用途には向かない。
- RTTも送信関数直前から受信INT入口までのソフトウェア計測であり、MCP2518FDのhardware timestampは使用していない。
- RTT試験はsequenceをpayloadへ格納するが、現状は応答照合、重複排除、timeout判定へ使用していない。
- Node B/CのRTT応答は1 msポーリングを使うため、その待ち時間が測定値へ含まれる。
- `clock_now_us()`は再起動すると0へ戻る。UTCや再起動をまたぐログ時刻は別途保持する必要がある。
- ペイロードはRP2040同士を前提としたlittle-endian。異種MCUと接続する場合はバイトオーダーを明示的に変換する。
- クラシックCAN専用コントローラ（MCP2515など）を同じバスへ接続しない。CAN FDフレームをエラーとして扱う可能性がある。

## 詰まったこと

| 症状 | 原因 | 解決 |
|---|---|---|
| FreeRTOS APIがリンクされない | ソースから`FreeRTOS.h`を読まない構成ではArduino-Picoが非RTOS側を選ぶ | RTOS実行部で`FreeRTOS.h`をインクルードする |
| `undefined reference to setup/loop` | `main.cpp`が`Arduino.h`を読まず、Arduino入口のリンケージが一致しない | `main.cpp`で`Arduino.h`をインクルードする |
| nativeテストで`Unknown board ID 'pico'` | 共通の`[env]`からPico設定まで継承していた | Pico設定を`[pico]`へ分離し、native環境から継承させない |
| Unityで`setUp/tearDown`が未定義になる | 空でもUnityが両関数を要求する | テスト実行ファイルへ空の`setUp()`と`tearDown()`を置く |
| Core 1から触るとISR時刻の保護が崩れる | `save_and_disable_interrupts()`が止めるのは実行中コアの割り込みだけ | CAN、ISR、`NodeState`をCore 0の単一タスクへ集約する |

## 失敗モード

| 症状 | 主な原因 | 確認 |
|---|---|---|
| `CAN init failed: 0x1` | MCP2518FDが設定モードへ移行しない | GP21/OSC1の4 MHz、電源、nCS、SPI配線を確認 |
| `CAN init failed: 0x80000000` | RP2040のSPI0ピン設定に失敗 | GP2=SCK、GP3=SDI、GP4=SDOの設定を確認 |
| `CAN init failed: 0x40000000` | GP21のクロック出力が遷移していない | `clock_gpio_init()`設定とGP21の競合を確認 |

ループバック診断でbit 29が立っている場合、bit 8～15にはMCP2518FDの`CiCON+2`をSPIで直接読み取った値が入ります。

| `CAN init failed` | SPIピンまたは初期化順序が違う | GP2～GP5と`SPI.begin()`前のピン設定を確認 |
| `TX FIFO full`が続く | ACKを返す相手がいない | 相手ノード、CANH/CANL、GND、500 kbps設定を確認 |
| ExternalLoopBackが通らない | TXCAN/RXCANまたはD/R配線が違う | IC 1番/4番ピンまで導通確認 |
| 自分のIDだけ受信する | ExternalLoopBackの消し忘れ | `mRequestedMode`を削除してNormalへ戻す |
| Node Aが2台になる | 同じ`nodeA`環境を複数台へ書き込んだ | 全台を`unified`へ統一するか、対応する固定環境を書き込む |
| `idCollision=1`になる | 固有IDの10 bit hashが別Picoと一致した | 衝突した1台を`nodeA`/`nodeB`/`nodeC`の未使用IDへ固定する |
| 受信が不安定・データ化け | 終端、GND、RSピン、長い配線 | 電源OFFで抵抗測定、RSをGND直結 |
| `No new RPxxxx device found yet` | COMポート競合または自動検出失敗 | モニタを閉じ、`upload_port`を削除。必要ならBOOTSEL起動 |
| SYNC offsetが大きく揺れる | バス混雑または受信処理の滞留 | バス負荷を下げ、CAN処理をCore 0の高優先度タスクへ集約 |

### 終端抵抗の判定（電源OFF）

| CANH-CANL間 | 状態 |
|---:|---|
| 約60 Ω | 120 Ω終端が2個。正常 |
| 約120 Ω | 終端が1個だけ、または片側ノードが未接続 |
| 開放 | バス配線または終端が接続されていない |

片方だけ先に起動して`TX FIFO full`になっても故障ではありません。CANはACKが得られるまで再送し、相手が起動すれば通信を再開します。起動直後にFIFO内の古い試験フレームが数件届くことがあります。
