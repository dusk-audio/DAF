# CMake file for the DAF example application #
# ------------------------------------------ #

daf_add_application(daf-example
  IDENTIFIER com.dusk-audio.daf-example
  PRODUCT_NAME "DAF Example"
  COMPANY_NAME "Dusk Audio"
  COPYRIGHT "Copyright (C) 2026 Dusk Audio"
  VERSION 1.0.0
  ICON icon.png)

target_sources(daf-example PRIVATE Main.cpp)

daf_embed_files(daf-example
  NAMESPACE Assets
  FILES icon.png about.txt)
