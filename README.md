# Raspberry Pi Pico + MCP2518FD CAN FD通信テスト

Raspberry Pi Pico（Earle Philhowerコア）とMCP2518FDを2組使い、CAN FD通信と簡易時刻同期を確認するPlatformIOプロジェクトです。同じファームウェアを両方のPicoへ書き込み、GP15の状態でNode A/Bを切り替えます。

## クイックスタート

1. 下記「配線構成」のとおり2ノードを組み、CANH、CANL、GNDを接続する。
2. Node AのGP15は未接続、Node BのGP15はGNDへ接続する。
3. 電源OFFでCANH-CANL間が約60 Ωであることを確認する。
4. Picoを1台ずつUSB接続し、それぞれへ同じファームウェアを書き込む。

   ```powershell
   pio run -e nodeA -t upload
   pio run -e nodeB -t upload
   ```

5. `pio device list`で各ノードのCOMポートを調べ、2ノードを起動してシリアルモニタを開く。

   ```powershell
   pio device monitor --port COM11 --baud 115200
   pio device monitor --port COM12 --baud 115200
   ```

   `COM11`と`COM12`は実際のポート名へ置き換えてください。

Node Aに`RX id=0x202`、Node Bに`RX id=0x201`と`SYNC offset=...`が継続して表示されれば成功です。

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

2ノード試験では上記を2組と、CANH/CANL/GND用の3本の配線が必要です。

## 仕様

### 通信設定

| 項目 | 設定 |
|---|---|
| MCU | Raspberry Pi Pico / RP2040 |
| Arduinoコア | Earle Philhower Arduino-Pico |
| CANコントローラ | MCP2518FD |
| MCP入力クロック | Pico XOSC 12 MHz ÷ 3 = 4 MHz |
| MCPシステムクロック | 4 MHz × 内蔵PLL 10 = 40 MHz |
| CANモード | Normal CAN FD |
| Arbitration/Data bitrate | 500 kbps / 500 kbps |
| Bit Rate Switching | なし（`DataBitRateFactor::x1`） |
| 送信ソフトウェアFIFO | 4フレーム |
| 受信ソフトウェアFIFO | 16フレーム |
| シリアル速度 | 115200 bps |

SN65HVD230はCAN FD専用品ではありませんが、BRSなしの500 kbpsでは実機通信を確認済みです。高速なデータ相を使う場合はCAN FD対応トランシーバへ交換してください。

### ノードとCAN ID

| GP15 | ノード | データID | 役割 |
|---|---|---:|---|
| OPEN / HIGH | Node A | `0x201` | 時刻マスタ |
| GND / LOW | Node B | `0x202` | 時刻フォロワ |

両ノードは500 msごとに8バイトの試験フレームを送信します。先頭4バイトは送信成功回数`uint32_t`、残りは未使用です。

### 簡易時刻同期

Node Aは1秒ごとに次のSYNCフレームを送信します。

| 項目 | 値 |
|---|---|
| CAN ID | `0x100` |
| DLC | 8バイト |
| Payload | 送信直前の`time_us_64()`（`uint64_t`、little-endian） |
| 受信時刻 | MCP2518FDのINT割り込み入口で取得 |
| 補正 | `master_tx_us + SYNC_PATH_DELAY_US - local_rx_us` |

これは動作確認用の片方向同期です。往復遅延推定、クロックドリフト補正、slew補正は行いません。固定遅延は`SYNC_PATH_DELAY_US`で実機校正できます。

### ビルド環境

主要設定は[platformio.ini](platformio.ini)にあります。

```ini
[env]
platform = https://github.com/maxgerhardt/platform-raspberrypi.git
board = pico
framework = arduino
board_build.core = earlephilhower
lib_deps = pierremolinaro/ACAN2517FD@^2.1.16
monitor_speed = 115200
```

ACAN2517FDは`DataBitRateFactor::x1`を正しく扱える2.1.16以降を使用します。`upload_port`は固定せず、picotoolの自動検出に任せています。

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
| GP21 | → | OSC1 | 4 MHz、OSC2は未接続 |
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
- Node BだけGP15をGNDへ接続する。

## 注意点

### 初期化順序

次の順序を変えないでください。

```text
4 MHzクロック開始 → 5 ms待機 → SPIピン設定 → SPI.begin() → can.begin()
```

- MCP2518FDはクロックがないとレジスタ読み書き検証に失敗するため、`clock_gpio_init()`を`can.begin()`より先に実行する。
- `SPI.setSCK/setTX/setRX`は`SPI.begin()`より先に実行する。
- GP21はPico基板から利用できるGPOUTピンとして使用している。他のGPIOへ単純には移せない。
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

問題を切り分ける場合は、`settings.mRequestedMode`を一時的に次の順で変更します。

1. `InternalLoopBack`でSPIと設定値を確認する。
2. `ExternalLoopBack`でTXCAN/RXCANとトランシーバを確認する。
3. 設定行を削除してNormal CAN FDに戻し、2ノードで確認する。

ExternalLoopBackのままでは自分のIDを受信します。通常動作では必ず相手のIDを受信していることを確認してください。

### FreeRTOSへ移行する場合

- 時刻源は`time_us_64()`のまま使用する。`millis()`やRTOS tickは同期時刻に使わない。
- CAN初期化、送受信、MCP2518FD割り込みはCore 0へ固定した1タスクに集約する。
- ACAN2517FDのSPIと内部FIFOを複数タスクや複数コアから直接触らない。
- 他タスクへ同期オフセットを渡す場合は、深さ1のFreeRTOSキューを使う。

### 現在の制限

- SYNCの送信時刻は`tryToSend()`直前であり、調停待ちと送信時間を含む。
- 受信時刻は直近のINT割り込み時刻を1個だけ保持する。高負荷で複数フレームが滞留する用途には向かない。
- ペイロードはRP2040同士を前提としたlittle-endian。異種MCUと接続する場合はバイトオーダーを明示的に変換する。
- クラシックCAN専用コントローラ（MCP2515など）を同じバスへ接続しない。CAN FDフレームをエラーとして扱う可能性がある。

## 失敗モード

| 症状 | 主な原因 | 確認 |
|---|---|---|
| `CAN init failed: 0x1` | MCP2518FDへクロックが届いていない | GP21/OSC1の4 MHz、電源、SPI配線を確認 |
| `CAN init failed` | SPIピンまたは初期化順序が違う | GP2～GP5と`SPI.begin()`前のピン設定を確認 |
| `TX FIFO full`が続く | ACKを返す相手がいない | 相手ノード、CANH/CANL、GND、500 kbps設定を確認 |
| ExternalLoopBackが通らない | TXCAN/RXCANまたはD/R配線が違う | IC 1番/4番ピンまで導通確認 |
| 自分のIDだけ受信する | ExternalLoopBackの消し忘れ | `mRequestedMode`を削除してNormalへ戻す |
| Node Aが2台になる | GP15の設定ミス | Node BのGP15をGNDへ接続 |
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
