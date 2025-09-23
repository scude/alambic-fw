# src/CMakeLists.txt — simple & robuste
# Choisit dynamiquement le dossier source (src/hmi ou src/sensors) selon l'env PlatformIO
set(SRC_BASE "${CMAKE_SOURCE_DIR}/src")
get_filename_component(SRC_BASE "${SRC_BASE}" REALPATH)

# 1) Détecte l'env via .pio/build/* (PlatformIO crée toujours ce fichier)
set(_env "")
file(GLOB _bp "${CMAKE_SOURCE_DIR}/.pio/build/*/build_properties.temp.cmake")
if(_bp)
    list(GET _bp 0 _bp_one)
    get_filename_component(_envdir "${_bp_one}" DIRECTORY)  # .../.pio/build/<ENV>
    get_filename_component(_env     "${_envdir}" NAME)       # <ENV>
endif()
string(TOLOWER "${_env}" _env_lc)

# 2) Détermine le rôle (tolérant) et construis un chemin ABSOLU (REALPATH)
if(_env_lc MATCHES "hmi")
    set(_role "hmi")
else()
    set(_role "sensors")  # défaut
endif()
set(APP_SRC_DIR "${SRC_BASE}/${_role}")
get_filename_component(APP_SRC_DIR "${APP_SRC_DIR}" REALPATH)

message(STATUS "App: env='${_env}' role='${_role}' SRC_BASE='${SRC_BASE}' APP_SRC_DIR='${APP_SRC_DIR}'")

# 3) Charge UNIQUEMENT ce sous-dossier (aucun re-préfixe)
file(GLOB app_sources
    "${APP_SRC_DIR}/*.c" "${APP_SRC_DIR}/*.cpp" "${APP_SRC_DIR}/*.cc"
)

if(NOT app_sources)
    file(GLOB _peek "${APP_SRC_DIR}/*")
    message(FATAL_ERROR
        "Aucun fichier source trouvé dans:\n  ${APP_SRC_DIR}\n"
        "Contenu vu: ${_peek}\n"
        "Attendu au moins main.c/.cpp et que le dossier s'appelle bien 'sensors' (avec s) ou 'hmi'."
    )
endif()

idf_component_register(SRCS ${app_sources})
