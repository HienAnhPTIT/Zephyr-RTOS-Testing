Dưới đây là file README.md hoàn chỉnh để đặt trực tiếp tại thư mục gốc automotive-bcm-zephyr/README.md.
README.md

Automotive BCM Verification Project (Zephyr RTOS | ESP32-S3 N16R8 & native_sim)

Dự án mô phỏng và kiểm thử tự động bộ điều khiển thân xe mini (Body Control Module — BCM) trên Zephyr RTOS, chạy chung một lõi nghiệp vụ (bcm_core) cho cả:
• Firmware độc lập trên phần cứng thật: ESP32-S3 DevKitC-1 N16R8 gắn 10 nút bấm vật lý và 10 LED phản hồi.
• Kiểm thử tự động ztest qua west twister & Jenkins (Docker): Chạy trên native_sim (virtual CAN zephyr,can-loopback + zephyr,gpio-emul), trên board thật (TWAI ở CAN_MODE_LOOPBACK), và đối chiếu 3 chiều giữa bấm tay thực tế, native_sim và ESP32-S3 thật.

1. Kiến trúc hệ thống & giao tiếp CAN nội bộ

• Bộ điều khiển CAN: TWAI tích hợp trên ESP32-S3 (hỗ trợ CAN 2.0A/B), cấu hình chế độ CAN_MODE_LOOPBACK để chạy gọn trên 1 board duy nhất (không cần dây nối ngoài hay CAN transceiver).
• Chân TWAI: TWAI_TX = GPIO 17, TWAI_RX = GPIO 18 (&uart1 đặt status = "disabled" để tránh trùng chân mặc định).
• Định dạng frame CAN (DLC = 6):
	• CAN ID = 0x120: Trạng thái hoạt động bình thường.
	• CAN ID = 0x121: Trạng thái lỗi FAULT.
	• Acceptance filter phần cứng: id = 0x120, mask = 0x7FE (chỉ nhận 0x120 và 0x121).
	• Cấu trúc 6 byte payload: [btn_lo, btn_hi, led_lo, led_hi, state_byte, xor_crc]
		• data[0..1]: Bitmask 10 nút bấm ổn định sau debounce (bit 0..9).
		• data[2..3]: Bitmask 10 LED đầu ra (bit 0..9).
		• data[4]: pwr (bit 0..1), gear (bit 2), head (bit 3..4), wiper (bit 5..6), fault_latched (bit 7).
		• data[5]: Checksum XOR của 5 byte đầu (data[0] ^ data[1] ^ data[2] ^ data[3] ^ data[4]).
• Nguyên tắc chốt đầu ra: Mọi thay đổi trạng thái được đóng gói thành frame CAN, gửi qua bus loopback và chỉ chốt cập nhật LED khi nhận lại đúng frame hợp lệ (khớp ID, DLC = 6 và xor_crc).

2. Cấu trúc thư mục dự án
automotive-bcm-zephyr/
├── CMakeLists.txt
├── prj.conf
├── README.md
├── boards/
│   ├── esp32s3_devkitc_esp32s3_procpu.overlay
│   └── native_sim.overlay
├── include/
│   └── bcm_core.h
├── src/
│   ├── bcm_core.c
│   └── main.c
├── tests/
│   ├── CMakeLists.txt
│   ├── prj.conf
│   ├── testcase.yaml
│   └── src/
│       └── test_bcm.c
├── scripts/
│   ├── compare_twister.py
│   └── summarize_twister.py
├── manual_baseline.csv
└── Jenkinsfile

Hiển thị mã
Tải biểu đồ xuống dưới dạng SVG (Đồ hoạ vectơ có thể mở rộng)

3. Sơ đồ đấu nối GPIO trên ESP32-S3 DevKitC-1 N16R8

Toàn bộ GPIO dùng mức logic 3.3 V (không cấp 5 V). Sơ đồ tránh hoàn toàn chân Flash nội bộ (GPIO 26–32), Octal PSRAM (GPIO 35–37), chân strapping (GPIO 0, 3, 45, 46), UART0 (GPIO 43, 44), USB (GPIO 19, 20) và LED RGB onboard (GPIO 38 / 48).
Lưu ý Devicetree trên ESP32-S3: GPIO 0..31 thuộc &gpio0, GPIO 32..48 thuộc &gpio1 với offset pin - 32 (GPIO 40 = <&gpio1 8>, GPIO 41 = <&gpio1 9>, GPIO 42 = <&gpio1 10>, GPIO 47 = <&gpio1 15>). Không dùng debug JTAG chân rời song song vì GPIO 40–42 được gán cho nút/LED.

3.1. 10 nút bấm (GPIO_PULL_UP | GPIO_ACTIVE_LOW, nhấn kéo xuống GND)


Bit	Alias Devicetree	GPIO	Devicetree	Vai trò trên xe	Thao tác & luật liên động chính
0
	btn-ign	GPIO 4	<&gpio0 4>	Nút START / STOP	Không đạp phanh: OFF <-> ACC. Giữ btn-brake ở PARK: đề lên IGN_ON. Đang ở DRIVE: chặn tắt máy và báo led-err.
1
	btn-brake	GPIO 5	<&gpio0 5>	Bàn đạp phanh	Nhấn giữ; sáng đèn phanh ở mọi nấc khóa; bắt buộc giữ khi đề lên IGN_ON hoặc đổi PARK <-> DRIVE.
2
	btn-left	GPIO 6	<&gpio0 6>	Xi-nhan trái	Toggle/latch khi IGN_ON; đảo thẳng sang trái nếu đang bật phải; giữ cùng btn-right báo xung đột (hoặc LAMP_TEST khi OFF).
3
	btn-right	GPIO 7	<&gpio0 7>	Xi-nhan phải	Đối xứng với btn-left.
4
	btn-hazard	GPIO 8	<&gpio0 8>	Đèn khẩn cấp	Nhấn ngắn bật/tắt ở mọi nấc khóa (tạm đè nhưng vẫn nhớ xi-nhan cũ); giữ >= 2000 ms để xóa FAULT khi nguồn lỗi đã tắt.
5
	btn-fault	GPIO 9	<&gpio0 9>	Giả lập lỗi bus / va chạm	Bật/tắt nguồn lỗi (0x121); khi kích hoạt sẽ tự mở chốt cửa và ngắt xi-nhan/gạt mưa.
6
	btn-headlight	GPIO 16	<&gpio0 16>	Đèn pha/cos & đá pha	Nhấn ngắn (< 400 ms) khi IGN_ON xoay vòng OFF -> COS -> PHA; giữ >= 400 ms ở mọi nấc để đá pha tạm thời.
7
	btn-lock	GPIO 2	<&gpio0 2>	Khóa cửa trung tâm	Toggle khóa/mở (hoạt động cả khi OFF); nhấn trong lúc Follow-Me-Home sẽ tắt sớm đèn dẫn đường và khóa cửa.
8
	btn-wiper	GPIO 1	<&gpio0 1>	Công tắc gạt mưa	Hoạt động ở ACC và IGN_ON, xoay vòng OFF -> INT -> FAST; tự tắt khi về OFF.
9
	btn-gear	GPIO 42	<&gpio1 10>	Chuyển số PARK <-> DRIVE	Chỉ đổi khi IGN_ON và đang giữ btn-brake; sang DRIVE tự khóa cửa, về PARK tự mở chốt cửa.


3.2. 10 LED phản hồi (GPIO_ACTIVE_HIGH, nối qua trở hạn dòng 220–330 Ω về GND)


Bit	Alias Devicetree	GPIO	Devicetree	Đèn tương ứng	Hiển thị & chu kỳ nháy
0
	led-ign	GPIO 10	<&gpio0 10>	Khóa điện	Tắt (OFF), nháy 1000 ms (ACC), sáng liền (IGN_ON; chớp chào 10 LED 150 ms khi mới đề).
1
	led-brake	GPIO 11	<&gpio0 11>	Đèn phanh	Sáng liền khi giữ btn-brake, nhả tắt ngay.
2
	led-left	GPIO 12	<&gpio0 12>	Xi-nhan trái	Nháy 500 ms khi bật trái; nháy đồng bộ cùng led-right khi HAZARD bật.
3
	led-right	GPIO 13	<&gpio0 13>	Xi-nhan phải	Nháy 500 ms khi bật phải; nháy đồng bộ cùng led-left khi HAZARD bật.
4
	led-hazard	GPIO 14	<&gpio0 14>	Đèn nút Hazard	Nháy 500 ms khi HAZARD bật.
5
	led-err	GPIO 15	<&gpio0 15>	Cảnh báo lỗi	Sáng liền khi sai liên động hoặc giữ LEFT + RIGHT ở IGN_ON; nháy nhanh 125 ms khi FAULT.
6
	led-headlight	GPIO 21	<&gpio0 21>	Đèn pha / cos	Tắt / COS (35%) / PHA hoặc đá pha (100%); giữ Follow-Me-Home 5000 ms nếu tắt máy từ COS.
7
	led-lock	GPIO 47	<&gpio1 15>	Chốt khóa cửa	Sáng liền khi khóa, tắt khi mở; tự mở khi về PARK hoặc vào FAULT.
8
	led-wiper	GPIO 41	<&gpio1 9>	Báo gạt mưa	Tắt (OFF), nháy 1500 ms (INT), nháy 400 ms (FAST).
9
	led-gear	GPIO 40	<&gpio1 8>	Báo chế độ số	Tắt (PARK), sáng liền (DRIVE).


3.3. Hằng số thời gian chính (include/bcm_core.h)

• BCM_DEBOUNCE_MS = 30 ms
• BCM_HL_PASS_MS = 400 ms (ngưỡng phân biệt nhấn ngắn và giữ đá pha)
• BCM_HZD_CLEAR_MS = 2000 ms (ngưỡng giữ btn-hazard để xóa FAULT)
• BCM_FMH_MS = 5000 ms (thời gian đèn dẫn đường Follow-Me-Home)

4. Bộ 160 testcase ISTQB & phân nhóm tag

Mỗi test case được cô lập qua before_each (bcm_core_reset(&g_ctx) và k_msgq_purge(&test_rx_q)) để chạy độc lập và retry theo từng tag trên Jenkins.

Tag trong tests/testcase.yaml	Dải mã	Tổng case	Bấm tay	twister	Nội dung kiểm thử
bcm.comb_ign_off
	TC_001–TC_032	32	32	32	Tổ hợp nút ở OFF (nguồn thường trực B+: phanh, Hazard, đá pha, khóa cửa) và chuyển sang ACC / IGN_ON.
bcm.comb_ign_on
	TC_033–TC_064	32	32	32	Tổ hợp lái xe ở IGN_ON (xi-nhan, đèn COS/PHA, gạt mưa, sang số DRIVE, tự khóa/mở cửa, FMH).
bcm.seq_fsm
	TC_065–TC_100	36	36	36	Chuỗi chuyển trạng thái FSM: ghi nhớ xi-nhan qua Hazard, hủy sớm FMH, vòng modulo 3, chu trình chuyến đi.
bcm.fault_recovery
	TC_101–TC_128	28	28	28	Kích hoạt FAULT (0x121), tự mở cửa thoát hiểm, lỗi chốt, xóa lỗi bằng giữ btn-hazard 2 s, lỗi CRC/DLC/ID lạ.
bcm.conflict_chord
	TC_129–TC_148	20	20	20	Xung đột đa phím (LEFT + RIGHT), chặn tắt máy ở DRIVE, chế độ LAMP_TEST quét 10 LED khi OFF.
bcm.timing_edge
	TC_149–TC_160	12	0	12	Biên 29/30 ms debounce, 399/400 ms đá pha, 1999/2000 ms xóa lỗi, 4999/5000 ms FMH, chu kỳ nháy, burst 16 frame và đo loopback_rtt_us.
Tổng cộng
	TC_001–TC_160	160	148	160	Tag bcm chạy toàn bộ 6 nhóm cùng lúc.


5. Hướng dẫn build & chạy cục bộ


5.1. Build & nạp firmware độc lập lên ESP32-S3 N16R8

bash
west build -p always -b esp32s3_devkitc/esp32s3/procpu . -- \
  -DDTC_OVERLAY_FILE=boards/esp32s3_devkitc_esp32s3_procpu.overlay
west flash
Hãy thận trọng khi sử dụng mã.

5.2. Chạy kiểm thử tự động trên native_sim

bash
west twister -T tests -p native_sim/native/64 \
  --tag bcm \
  -O out_sim \
  -x DTC_OVERLAY_FILE=$PWD/boards/native_sim.overlay
Hãy thận trọng khi sử dụng mã.

5.3. Chạy kiểm thử tự động trên ESP32-S3 thật

bash
west twister -T tests -p esp32s3_devkitc/esp32s3/procpu \
  --tag bcm \
  -O out_hw \
  --device-testing \
  --device-serial /dev/ttyACM0 \
  --device-serial-baud 115200 \
  -x DTC_OVERLAY_FILE=$PWD/boards/esp32s3_devkitc_esp32s3_procpu.overlay
Hãy thận trọng khi sử dụng mã.

5.4. Xuất báo cáo tổng hợp & đối chiếu 3 chiều

bash
python3 scripts/summarize_twister.py summary out_sim out_hw
python3 scripts/compare_twister.py out_sim out_hw manual_baseline.csv
Hãy thận trọng khi sử dụng mã.
• summary_report.md & summary_line.txt: Thống kê PASS / FAIL / SKIP / TOTAL và danh sách failed_tags.
• comparison_report.md: Bảng đối chiếu giữa thời gian bấm tay (manual_baseline.csv), native_sim, ESP32-S3 thật và chỉ số loopback_rtt_us (CAN 0x120, DLC = 6).

6. Vận hành pipeline trên Jenkins (Docker)

Khi chạy Jenkins trong Docker và test trên board thật, truyền cổng serial của ESP32-S3 vào container (ví dụ --device=/dev/ttyACM0:/dev/ttyACM0 và quyền nhóm dialout).

Tham số build trên Jenkins


Tham số	Loại	Giá trị	Ý nghĩa

| ACTION | choice | run, retry | run: chạy theo TAG đã chọn; retry: tự đọc các tag failed/error từ out_sim/twister.json và out_hw/twister.json để chạy lại (fallback về TAG nếu không có tag lỗi cũ). |
| TAG | choice | bcm, bcm.comb_ign_off, bcm.comb_ign_on, bcm.seq_fsm, bcm.fault_recovery, bcm.conflict_chord, bcm.timing_edge | Chọn toàn bộ (bcm) hoặc chạy riêng từng nhóm. |
| TARGET | choice | native_sim, esp32s3, compare_both | Chọn môi trường mô phỏng, board thật, hoặc chạy cả hai và sinh bảng so sánh. |
| SERIAL_PORT | string | /dev/ttyACM0 | Cổng serial kết nối ESP32-S3 trong container. |

Kết quả hiển thị sau mỗi build

• Dòng mô tả build (currentBuild.description): Hiển thị trực tiếp PASS, FAIL, SKIP cho out_sim và out_hw.
• Tab Test Result: Jenkins nhập `twister_report.xml` của từng target qua plugin JUnit để hiển thị từng testcase TC_001–TC_160. `twister.xml` chỉ tổng hợp trạng thái theo suite.
• Artifacts lưu trữ: summary_report.md, comparison_report.md, out_*/twister.json.
Nếu bạn muốn bổ sung thêm sơ đồ đấu nối nút/LED dạng ASCII hoặc hướng dẫn cấu hình container Docker cho Jenkins (lệnh docker run map cổng COM và biến ZEPHYR_BASE) ngay trong README.md, cho mình biết để mình chèn thêm.
