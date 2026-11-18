
DC_UP_ARGS ?= --exit-code-from pio --remove-orphans

all: upload

upload:
	RUN_ARGS='-t upload --upload-port /dev/ttyACM0' docker compose up $(DC_UP_ARGS)

build:
	docker compose up $(DC_UP_ARGS)
