# My-Pico — Banqiao Daytime Weather LCD (Pico 2 W + FreeRTOS SMP)

> 📘 **完整設定與操作指南（含 Wi-Fi 密碼設定、中央氣象署授權碼申請與燒錄步驟）請見 [USAGE.md](USAGE.md)**。

開機後由 Raspberry Pi Pico 2 W 自動連上家中 Wi-Fi，透過 NTP 取得台灣時間（UTC+8），並直接以 HTTPS 呼叫中央氣象署 Open Data（`F-D0047-069` 新北市板橋區逐 3 小時預報），在 **Grove-LCD RGB Backlight V3.0** 上以**背光顏色**顯示當天 09:00–19:00 會不會下雨，並以英文與數字顯示**平均氣溫**與**平均相對濕度**。

---

## 硬體接線（Grove Shield for Pi Pico）

- **LCD 模組**：Grove-LCD RGB Backlight **V3.0**（文字位址 `0x3E`、RGB 背光 `0x62`）
- **插槽**：插在 Grove Shield 的 **`I2C1`**（`SDA = GP6`、`SCL = GP7`）
- **電壓開關**：將 Grove Shield 上的電源切換開關撥到 **`5V`**
  - RP2350 的一般數位腳位（含 GP6/GP7）在晶片上電時具 5V 容忍能力。
  - ⚠️ 請勿將 5V 模組接到類比腳位 `A0–A2`（GP26–GP28），也不要在 5V 模式下同時混接僅支援 3.3V 的 Grove 模組。

---

## LCD 顯示與背光顏色說明

```text
09-19 RAIN  80%
T:21.5C RH: 84%
```

- **🟢 綠色（降雨機率 < 30%）**：`DRY` — 不太會下雨
- **🟡 橘黃色（30% ~ 59%）**：`MAYBE` — 可能下雨，建議帶傘
- **🔴 紅色（≥ 60%）**：`RAIN` — 很可能會下雨，記得帶傘
- 若在晚上 **19:00 之後**開機，會自動切換查詢**明天** 09:00–19:00 並於左上角顯示日期（例如 `12/27 RAIN  80%`）。
- 之後每隔 `WEATHER_REFRESH_MINUTES`（預設 60 分鐘）自動更新一次。

---

## 軟體架構（FreeRTOS SMP 雙核）

- **Core 0 (`Weather_Net`)**：初始化 CYW43 Wi-Fi、NTP 對時、以 lwIP + mbedTLS (HTTPS) 抓取中央氣象署資料並計算 09:00–19:00 指標，透過 Queue 傳送顯示結果。
- **Core 1 (`LCD_Display`)**：專責控制 `I2C1` 與 Grove RGB LCD V3.0 畫面及背光顏色更新。

---

## 設定 Wi-Fi 與中央氣象署授權碼

1. 到 [中央氣象署氣象資料開放平臺](https://opendata.cwa.gov.tw/) 免費註冊並「取得授權碼」（格式 `CWA-...`）。
2. 在專案目錄下複製範例檔建立 `secrets.h`（已加入 `.gitignore`，不會被推上 GitHub）：
   ```bash
   cp secrets.h.example secrets.h
   ```
3. 編輯 `secrets.h`，填入家裡 Wi-Fi 的 `WIFI_SSID`、`WIFI_PASSWORD` 與 `CWA_API_KEY`。
   - 如果還沒申請授權碼，也可以先只填 Wi-Fi（或直接編譯），程式會自動進入 **LCD 顏色展示 Demo 模式**，方便先驗證 LCD 與 Wi-Fi / NTP！

---

## Linux VM 編譯指令

```bash
cd ~/Rasp_pico/My-Pico
git checkout weather-lcd
cp secrets.h.example secrets.h   # 填入 Wi-Fi 與 CWA_API_KEY

rm -rf build
mkdir build
cd build
cmake -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2_w ..
make -j$(nproc)
```

編譯完成後將 `build/pico2w_app.uf2` 燒錄至 Pico 2 W 即可。

---

## 環境版本筆記

- **pico-sdk**：`2.1.0` (`95ea6acad131124694cda1c162c52cd30e0aece0`)
- **FreeRTOS-Kernel**：Raspberry Pi RP2350 port (`4f7299d6ea746b27a9dd19e87af568e34bd65b15`, `RP2350_ARM_NTZ/non_secure`)
