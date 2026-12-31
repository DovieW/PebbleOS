# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(mic_manager.c mic_source.c)
pbl_library_sources_ifdef(CONFIG_SERVICE_MIC_MANAGER_PAIR mic_pair.c)
