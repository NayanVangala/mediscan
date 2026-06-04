CC      = clang
BREW    = /opt/homebrew

CFLAGS  = -Wall -Wextra -O2 \
          -I$(BREW)/include \
          -Isrc/vendor \
          -DCURL_STATICLIB

LDFLAGS = -L$(BREW)/lib \
          -lavdevice -lavformat -lavcodec -lavutil -lswscale -lswresample \
          -ltesseract -lleptonica \
          -lcurl \
          -lpthread \
          -framework CoreFoundation \
          -framework CoreMedia \
          -framework CoreVideo \
          -framework AVFoundation \
          -framework AudioToolbox \
          -framework VideoToolbox \
          -framework Security \
          -framework Foundation

SRC = src/main.c \
      src/server.c \
      src/camera.c \
      src/ocr.c \
      src/drug_parser.c \
      src/drug_lookup.c \
      src/tts.c \
      src/state.c \
      src/vendor/cJSON.c

TARGET = mediscan

.PHONY: all clean run

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
