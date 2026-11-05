# CCPLC convenience targets. `make help` lists them.
SHELL := /bin/bash
BACKEND := backend
FRONTEND := frontend

.PHONY: help dev backend frontend test release sdk docker-build up down logs ps install-service clean

help:            ## list targets
	@grep -E '^[a-z-]+:.*##' $(MAKEFILE_LIST) | sed 's/:.*##/\t/'

dev:             ## run backend + Vite dev server (http://localhost:5173)
	./scripts/dev.sh

backend:         ## build the C++ backend (Release) and run its unit tests
	cmake -S $(BACKEND) -B $(BACKEND)/build -DCMAKE_BUILD_TYPE=Release
	cmake --build $(BACKEND)/build -j$$(nproc)
	ctest --test-dir $(BACKEND)/build --output-on-failure

frontend:        ## lint + production build of the dashboard (frontend/dist)
	cd $(FRONTEND) && npm ci && npm run lint && npm run build

test: backend    ## backend unit tests + frontend lint
	cd $(FRONTEND) && npm run lint

release: backend frontend  ## native release build (backend binary + frontend/dist)

sdk:             ## copy the host DX-RT runtime into backend/third_party/dxrt-sdk (for Docker)
	./scripts/stage-dxrt-sdk.sh

docker-build: sdk  ## build both Docker images
	docker compose build

up:              ## start the stack in the background
	docker compose up -d

down:            ## stop the stack
	docker compose down

logs:            ## follow the logs
	docker compose logs -f --tail=200

ps:              ## container status + health
	docker compose ps

install-service: release  ## install as a native systemd service (no Docker)
	sudo ./scripts/install-service.sh

clean:           ## remove build outputs
	rm -rf $(BACKEND)/build $(FRONTEND)/dist
