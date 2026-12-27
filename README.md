# My-Pico — Banqiao Daytime Weather LCD (Pico 2 W + FreeRTOS SMP)

> 📘 **完整設定與操作指南（含 Wi-Fi 密碼設定、中央氣象署授權碼申請、安全接線與燒錄步驟）請見 [USAGE.md](USAGE.md)**。

開機後由 Raspberry Pi Pico 2 W 自動連上家中 Wi-Fi，透過 NTP 取得台灣時間（UTC+8），並直接以 HTTPS 呼叫中央氣象署 Open Data（`F-D0047-069` 新北市板橋區逐 3 小時預報），在 **Grove-LCD RGB Backlight V3.0** 上以**背光顏色**顯示當天 09:00–19:00 會不會下雨，同時顯示室外預報平均氣溫／濕度，並透過 **Grove Temperature Sensor v1.2** 每 2 秒即時顯示室內溫度。

---

## 硬體接線（Grove Shield for Pi Pico）

- **電壓開關**：將 Grove Shield 上的電源切換開關撥到 **`5V`**（V3.0 LCD 需 5V 才看得到文字）
- **Grove-LCD RGB Backlight V3.0**：插在 **`I2C1`**（`SDA = GP6`、`SCL = GP7`；文字位址 `0x3E`、RGB 背光 `0x62`）
- **Grove Temperature Sensor v1.2**：用原廠 4-pin Grove 線直接插在 **`A0`**（`GP26 / ADC0`）
  - 內部為 100kΩ 被動分壓電路，程式已內建 `5.0V / 3.3V` 分壓補償；5°C ~ 39°C 可精準量測，5°C ~ 50°C 硬體安全（避免接觸 > 40°C 高溫熱源造成讀數飽和）。

---

## LCD 顯示與背光顏色說明（排版 2）

```text
09-19 RAIN  80%
O:21C 84% I:24.8
```

- **第一行（板橋 09:00–19:00 降雨預報）**：
  - 🟢 **綠色（< 30%）**：`DRY` — 不太會下雨
  - 🟡 **橘黃色（30% ~ 59%）**：`MAYBE` — 可能下雨，建議帶傘
  - 🔴 **紅色（≥ 60%）**：`RAIN` — 很可能會下雨，記得帶傘
  - 若在晚上 **19:00 之後**開機，會自動切換查詢**明天** 09:00–19:00 並於左上角顯示日期（例如 `12/27 RAIN  80%`）。
- **第二行（室外預報 ＋ 室內實測）**：
  - `O:21C 84%`：板橋區 09:00–19:00 預報平均氣溫與相對濕度（每 60 分鐘自動更新）
  - `I:24.8`：室內即時溫度（由 Core 1 每 2 秒更新；未接感測器時顯示 `I:--.-`）

---

## 軟體架構（FreeRTOS SMP 雙核）

- **Core 0 (`Weather_Net`)**：初始化 CYW43 Wi-Fi（關閉省電模式）、NTP 對時與中央氣象署 HTTPS 抓取（各內建 3 次自動重試與失敗自動重連 Wi-Fi），透過 Queue 傳送天氣結果。
- **Core 1 (`LCD_Temp`)**：專責控制 `I2C1` Grove RGB LCD V3.0 與 `ADC0 (GP26)` Grove Temperature Sensor v1.2，每 2 秒即時更新室內溫度。

---

## 設定與編譯（Linux VM）

```bash
cd ~/Rasp_pico/AntigravityProject/My-Pico
git fetch origin
git checkout weather-lcd
cp secrets.h.example secrets.h   # 填入 2.4GHz Wi-Fi 與 CWA_API_KEY

rm -rf build && mkdir build && cd build
cmake -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2_w ..
make -j$(nproc)
```

詳細步驟與除錯方式請參考 [USAGE.md](USAGE.md)。

---

## 環境版本筆記

- **pico-sdk**：`2.1.0` (`95ea6acad131124694cda1c162c52cd30e0aece0`)
- **FreeRTOS-Kernel**：Raspberry Pi RP2350 port (`4f7299d6ea746b27a9dd19e87af568e34bd65b15`, `RP2350_ARM_NTZ/non_secure`)
