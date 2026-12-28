# 板橋區天氣 RGB LCD 使用說明（Pico 2 W + Grove Shield）

這份指南會一步步帶你完成硬體接線、申請中央氣象署授權碼、設定家中 Wi-Fi（SSID 與密碼），以及在 Linux VM 編譯並燒錄到 **Raspberry Pi Pico 2 W**。

---

## 1. 需要向中央氣象署申請帳號／授權碼嗎？

**需要（完全免費）**。  
中央氣象署的開放資料 API（Open Data）必須在網址帶入個人授權碼（`Authorization=CWA-...`）才能下載新北市板橋區的天氣預報。

> 💡 **還沒申請前可以先測試嗎？**  
> **可以！** 程式內建了 **Demo 展示模式**：
> - 若還沒建立 `secrets.h`：開機後 LCD 會自動輪播綠／橘／紅三種背光與範例氣溫濕度，方便先驗證 LCD 接線。
> - 若只填了 Wi-Fi、還沒填氣象署授權碼：開機後會連上 Wi-Fi 並完成 NTP 台灣時間對時，再進入 LCD 顏色展示模式。

### 免費申請中央氣象署授權碼步驟（約 2 分鐘）
1. 開啟瀏覽器前往 [中央氣象署氣象資料開放平臺](https://opendata.cwa.gov.tw/)。
2. 點選右上角 **註冊 / 登入**（可使用 Email 或第三方帳號登入）。
3. 登入後在會員中心點選 **「取得授權碼」**。
4. 複製產生的授權碼（格式類似 `CWA-12345678-ABCD-EFGH-IJKL-1234567890AB`），稍後填入 `secrets.h` 的 `CWA_API_KEY`。

---

## 2. 硬體接線（Grove Shield + RGB LCD V3.0 + Temp v1.2 + Button v1.1）

### A. Grove-LCD RGB Backlight V3.0（走 5V）
1. 將 **Raspberry Pi Pico 2 W** 穩固插在 **Grove Shield for Pi Pico** 上（注意 USB 接頭方向對齊板子標示）。
2. 用 4-pin Grove 連接線，將 **Grove-LCD RGB Backlight V3.0** 接到 Shield 的 **`I2C1`** 插槽：
   - 對應腳位：`SDA = GP6`、`SCL = GP7`
   - V3.0 內部 I2C 位址：文字顯示 `0x3E`、RGB 背光（PCA9633）`0x62`
3. 將 Grove Shield 上的電源切換開關（`3.3V / 5V`）撥到 **`5V`**：
   - V3.0 背光與液晶對比度需要 5V 供電，若撥在 3.3V 螢幕字會過淡或看不見。
   - Pico 2 W（RP2350）的一般數位腳位（GP6/GP7/GP18）在通電時支援 5V 容忍，可安全使用。

### B. Grove - Temperature Sensor v1.2（直接用原廠 Grove 線插 `A0`）
Grove Temperature Sensor v1.2 是純被動 100kΩ NTC 熱敏電阻分壓模組（腳位 `SIG / NC / VCC / GND`），直接用原本的 4-pin Grove 線插在 Shield 的 **`A0`**（`GP26 / ADC0`）即可：
- 在 Shield **`5V`** 模式下，室內溫度 **5°C ~ 39°C** 經 100kΩ 分壓後的輸出電壓為 `1.31V ~ 3.27V`（皆在 Pico 2 W 的 3.3V ADC 範圍內），程式已內建 `5.0V / 3.3V` 分壓補償公式；**5°C ~ 50°C** 硬體均安全。
- ⚠️ **注意**：請用於一般室內室溫量測，**不要**將感測器接觸超過 40°C 的高溫熱源（例如熱水、吹風機），否則輸出電壓會超過 3.3V 造成讀數飽和。
- 若與家中溫度計相比有 1°C 左右偏差，通常是 USB 供電實際電壓略低於 5.0V（如 4.85V–4.95V），可微調 `grove_temp_sensor.h` 中的 `GROVE_TEMP_SUPPLY_V` 校正。

### C. Grove - Button v1.1（直接用原廠 Grove 線插 `D18`）
用原廠 4-pin Grove 線將 **Grove - Button v1.1** 插在 Shield 的 **`D18`**（`GP18`）：
- 模組內建 10kΩ 下拉電阻（放開 = `LOW`、按下 = `HIGH`），`GP18` 在 RP2350 上支援 5V 容忍，於 Shield `5V` 模式可直接安全使用（並保留 `D16` 給未來擴充伺服馬達）。

---

## 3. 輸入 Wi-Fi SSID、密碼與氣象署授權碼

為了避免你的 Wi-Fi 密碼與氣象署授權碼外洩到公開的 GitHub，`secrets.h` 已經加入 `.gitignore`，**不會**被 `git push` 上去。請在 Linux VM 的專案資料夾中手動建立它：

### 步驟 1：下載並切換到 `weather-lcd` 分支
```bash
cd ~/Rasp_pico/My-Pico
git fetch origin
git checkout weather-lcd
git pull origin weather-lcd
```

### 步驟 2：從範例檔建立 `secrets.h`
```bash
cp secrets.h.example secrets.h
nano secrets.h
```
（你也可以用 `vim` 或 VS Code 編輯 `secrets.h`）

### 步驟 3：填入你的 Wi-Fi 與授權碼
將 `secrets.h` 內的這三行改成你的實際資料（保留雙引號 `""`）：

```c
#define WIFI_SSID               "你家的2.4GHz_WiFi名稱"
#define WIFI_PASSWORD           "你家的WiFi密碼"

#define CWA_API_KEY             "CWA-貼上你的中央氣象署授權碼"
```

> ⚠️ **Wi-Fi 注意事項**：
> - Pico 2 W 的無線晶片（CYW43439）**只支援 2.4 GHz Wi-Fi（WPA2）**，不支援純 5 GHz 頻段！如果家裡路由器有分開命名（例如 `Home_2.4G` 與 `Home_5G`），請填 2.4G 的 SSID。
> - 帳號密碼區分大小寫，請確認雙引號內前後沒有多餘空白。

### 選用調整項目（都在 `secrets.h` 裡）
| 巨集名稱 | 預設值 | 說明 |
| :--- | :--- | :--- |
| `CWA_DATASET_ID` | `"F-D0047-069"` | 新北市未來 3 天逐 3 小時預報資料集 |
| `CWA_LOCATION_ENCODED` | `"%E6%9D%BF%E6%A9%8B%E5%8D%80"` | URL 編碼後的 `板橋區` |
| `RAIN_WARN_THRESHOLD` | `30` | 橘黃色警戒背光的降雨機率門檻（%） |
| `RAIN_HIGH_THRESHOLD` | `60` | 紅色下雨背光的降雨機率門檻（%） |
| `GROVE_BUTTON_GPIO` | `18` | 按鈕腳位（預設對應 Grove Shield `D18`） |
| `LCD_AWAKE_SECONDS` | `60` | 每次按下按鈕後 LCD 保持點亮的秒數（預設 60 秒） |

存檔離開（在 `nano` 中按 `Ctrl + O` → `Enter` → `Ctrl + X`）。

---

## 4. 在 Linux VM 編譯並燒錄到 Pico 2 W

### 編譯產生 `.uf2`
```bash
cd ~/Rasp_pico/My-Pico
rm -rf build
mkdir build
cd build
cmake -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2_w ..
make -j$(nproc)
```

> 確認 `cmake` 輸出中有出現 `-- Using user secrets.h`，代表已正確讀到你的 Wi-Fi 與授權碼設定。

### 燒錄到 Pico 2 W
1. 按住 Pico 2 W 板子上的 **`BOOTSEL`** 按鈕不放，插上 USB 線連到電腦後放開。
2. 電腦會出現名為 **`RP2350`** 的磁碟機。
3. 將 `build/pico2w_app.uf2` 拖曳複製進 `RP2350` 磁碟機，複製完成後 Pico 2 W 會自動重開機並執行！

---

## 5. 按鈕喚醒運作流程與 LCD 顏色說明

1. **通電待機**：開機後 LCD 會自動保持**熄滅**（畫面關閉＋背光關閉），不主動連網，靜待按下按鈕。
2. **按下 `D18` 按鈕**：LCD 立刻點亮，並開始 **60 秒**計時，依序自動執行（NTP 與 CWA 各內建最多 3 次重試）：
   - **紫藍色背光**：`Connecting WiFi`（連線家中 Wi-Fi）
   - **青藍色背光**：`Syncing NTP 1/3`（透過 NTP 取得台灣時間 UTC+8）
   - **淡白色背光**：`Fetch CWA 1/3`（透過 HTTPS 抓取板橋區 09:00–19:00 預報）
   - **顯示當日 09:00–19:00 天氣預報 ＋ 室內即時溫度**：
3. **亮起期間防誤觸**：在 LCD 亮著的 60 秒內，再按按鈕**不會有任何作用**（不會重設計時，也不會重複連線）。
4. **滿 60 秒自動熄滅**：LCD 自動清空並關閉顯示與背光，Wi-Fi 自動斷線回到待機，等到下次再按下按鈕才會重新連線與顯示。

```text
09-19 RAIN  80%
O:21C 84% I:24.8
```

### 背光顏色對照（可以跟孩子一起看！）
| 背光顏色 | 狀態字樣 | 09:00–19:00 最高降雨機率 | 意思 |
| :--- | :--- | :--- | :--- |
| 🟢 綠色 | `DRY` | `< 30%` | 不太會下雨，可以放心出門 |
| 🟡 橘黃色 | `MAYBE` | `30% ~ 59%` | 可能會下雨，建議帶摺疊傘 |
| 🔴 紅色 | `RAIN` | `≥ 60%` | 很可能會下雨，一定要帶雨具！ |

- **晚上 19:00 後開機**：當天白天時段已結束，程式會自動改查**明天 09:00–19:00**，第一行左側會顯示明天日期（例如 `12/27 RAIN  80%`）。
- **第二行數值（排版 2）**：
  - `O:21C 84%`：板橋區 09:00–19:00 室外預報的**平均氣溫（°C）**與**平均相對濕度（%）**。
  - `I:24.8`：Grove Temperature Sensor v1.2 實測的**室內即時溫度（°C）**，由 Core 1 **每 2 秒自動更新**（若未接感測器會顯示 `I:--.-`）。

---

## 6. 除錯與常見問題

若想看詳細的運作過程，可以在 Pico 2 W 透過 USB 接電腦時開啟序列埠監看（115200 bps）：
- Linux：`screen /dev/ttyACM0 115200` 或 `minicom -b 115200 -o -D /dev/ttyACM0`
- Windows：使用 PuTTY / Tera Term 連接對應的 `COM` 埠

### 常見狀況排解
- **LCD 背光有亮但完全沒字／字很淡**：確認 Grove Shield 電源開關已撥到 **`5V`**，且插在 **`I2C1`**。
- **一直停在 `WiFi Failed!`**：確認填的是 **2.4 GHz** Wi-Fi，且 `secrets.h` 內 SSID 與密碼完全正確。
- **顯示 `API_KEY_401`**：中央氣象署授權碼有誤、多了空白，或尚未啟用，請重新確認 `CWA_API_KEY`。
- **顯示 `NTP Sync Failed`**：確認家裡 Wi-Fi 可以連到外部網際網路（UDP Port 123 未被路由器封鎖）。
- **顯示 `NET_CONN_ERR` / `NET_TIMEOUT`**：可能是氣象署伺服器暫時忙碌，程式會每 30 秒自動重試。
