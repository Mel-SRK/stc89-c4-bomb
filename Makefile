# 项目配置
TARGET = c4
SRC = $(TARGET).c
MCU = stc89
PORT = /dev/ttyUSB0

# 编译器和工具
CC = sdcc
CFLAGS = -mmcs51
UPLOAD = stcgal

# 中间文件
OBJS = $(TARGET).asm $(TARGET).lk $(TARGET).lst $(TARGET).map \
       $(TARGET).mem $(TARGET).rel $(TARGET).rst $(TARGET).sym

# 默认目标：编译
all: $(TARGET).ihx

# 编译规则
$(TARGET).ihx: $(SRC)
	$(CC) $(CFLAGS) $(SRC)

# 烧录到板子
upload: $(TARGET).ihx
	$(UPLOAD) -P $(MCU) -p $(PORT) $(TARGET).ihx

# 清理中间文件
clean:
	rm -f $(OBJS)

# 清理所有生成文件（包括 .ihx）
distclean: clean
	rm -f $(TARGET).ihx

# 一键编译+烧录
flash: all upload

.PHONY: all upload clean distclean flash
