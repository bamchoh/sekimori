# Builds the browser UI in web/ with npm (Node.js 20 or newer) into web/dist/index.html.
# Set SEKIMORI_WEB_HTML to a file built elsewhere to skip npm.
function(sekimori_web_page out_var)
  if(SEKIMORI_WEB_HTML)
    set(${out_var} ${SEKIMORI_WEB_HTML} PARENT_SCOPE)
    return()
  endif()
  find_program(SEKIMORI_NPM NAMES npm.cmd npm)
  if(NOT SEKIMORI_NPM)
    message(FATAL_ERROR "npm (Node.js) is needed to build the web UI. Install Node.js 20 or newer, "
                        "or pass -DSEKIMORI_WEB_HTML=<built web/dist/index.html>.")
  endif()
  set(web ${PROJECT_SOURCE_DIR}/web)
  set(html ${web}/dist/index.html)
  set(stamp ${CMAKE_CURRENT_BINARY_DIR}/web_npm_ci.stamp)
  add_custom_command(
    OUTPUT ${stamp}
    COMMAND ${SEKIMORI_NPM} ci --no-audit --no-fund
    COMMAND ${CMAKE_COMMAND} -E touch ${stamp}
    WORKING_DIRECTORY ${web}
    DEPENDS ${web}/package.json ${web}/package-lock.json
    COMMENT "Installing the web UI's packages (npm ci)"
    VERBATIM)
  file(GLOB_RECURSE sources CONFIGURE_DEPENDS ${web}/src/*)
  add_custom_command(
    OUTPUT ${html}
    COMMAND ${SEKIMORI_NPM} run build
    WORKING_DIRECTORY ${web}
    DEPENDS ${stamp} ${sources} ${web}/index.html ${web}/vite.config.ts ${web}/tsconfig.json
    COMMENT "Building the web UI (npm run build)"
    VERBATIM)
  set(${out_var} ${html} PARENT_SCOPE)
endfunction()
