# Open-licensed fonts shipped beside the Linux/macOS executable (in fonts/).
# Gelasio matches Georgia's metrics and Selawik matches Segoe UI's, so layouts
# stay close to the Windows build. DejaVu and Noto Emoji cover IPA and symbols.

set(ENCARTA95_FONT_DIR ${CMAKE_BINARY_DIR}/fonts)
set(font_downloads ${CMAKE_BINARY_DIR}/_deps/fonts)
file(MAKE_DIRECTORY ${ENCARTA95_FONT_DIR})

function(encarta_download url sha256 dest)
    file(DOWNLOAD ${url} ${dest} EXPECTED_HASH SHA256=${sha256} STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        message(FATAL_ERROR "Download failed: ${url}: ${status}")
    endif()
endfunction()

set(gelasio https://raw.githubusercontent.com/SorkinType/Gelasio/7ab20e7e5c42791e603b9ee3201a0b49849cfdb2)
encarta_download(${gelasio}/fonts/ttf/Gelasio-Regular.ttf
    48c797fbe0e07c48a18cb962e7bdfa23f19618327dddf54093265328dc9eb39d ${ENCARTA95_FONT_DIR}/Gelasio-Regular.ttf)
encarta_download(${gelasio}/fonts/ttf/Gelasio-Bold.ttf
    e0ef3addf1acf35f5c6aef2be00d0a2c01363bf70a5950e16650976051a0c462 ${ENCARTA95_FONT_DIR}/Gelasio-Bold.ttf)
encarta_download(${gelasio}/fonts/ttf/Gelasio-Italic.ttf
    1d8bda4ff258bb8251eae4f7d7500c8d97d084136192bb264bc2305168765d1b ${ENCARTA95_FONT_DIR}/Gelasio-Italic.ttf)
encarta_download(${gelasio}/fonts/ttf/Gelasio-BoldItalic.ttf
    aa87e21b46aef3dcb50a68dc6e1946f0c0a9819d067e4be6a98a6daa8f5b3c16 ${ENCARTA95_FONT_DIR}/Gelasio-BoldItalic.ttf)
encarta_download(${gelasio}/OFL.txt
    b393cb01867c919b44381512120dc3e4c954c7b47e2035c405f3a324799a4d29 ${ENCARTA95_FONT_DIR}/LICENSE-Gelasio.txt)

set(noto https://raw.githubusercontent.com/google/fonts/5026800714d07231937d92eb4cceabf06e05d74e/ofl/notoemoji)
encarta_download("${noto}/NotoEmoji%5Bwght%5D.ttf"
    de6c18832938afc99caf132b39d6a30a19bac7f2e812e28db2535b4608d27551 ${ENCARTA95_FONT_DIR}/NotoEmoji.ttf)
encarta_download(${noto}/OFL.txt
    500bb1ccf43df7bbb522112f9133a52b16e1c35e809632f5d8609b179152de5b ${ENCARTA95_FONT_DIR}/LICENSE-NotoEmoji.txt)

encarta_download(https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip
    3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423 ${font_downloads}/selawik.zip)
file(ARCHIVE_EXTRACT INPUT ${font_downloads}/selawik.zip DESTINATION ${font_downloads}/selawik)
file(COPY ${font_downloads}/selawik/selawk.ttf ${font_downloads}/selawik/selawksb.ttf
    ${font_downloads}/selawik/selawkb.ttf DESTINATION ${ENCARTA95_FONT_DIR})
encarta_download(https://raw.githubusercontent.com/microsoft/Selawik/89362e84731d1f5777fa078fd4d5ebbd339e4378/LICENSE.txt
    77b7c2506d4efb22e09c8ccf10159f4956eab3ef7c007fef95de136bcf45300c ${ENCARTA95_FONT_DIR}/LICENSE-Selawik.txt)

encarta_download(https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-sans-ttf-2.37.zip
    5c6e497a2f36552cb5ffb112c413a6af39c0f3c47653662b90b4fa6499822fd7 ${font_downloads}/dejavu.zip)
file(ARCHIVE_EXTRACT INPUT ${font_downloads}/dejavu.zip DESTINATION ${font_downloads}/dejavu)
file(COPY ${font_downloads}/dejavu/dejavu-sans-ttf-2.37/ttf/DejaVuSans.ttf DESTINATION ${ENCARTA95_FONT_DIR})
file(COPY_FILE ${font_downloads}/dejavu/dejavu-sans-ttf-2.37/LICENSE ${ENCARTA95_FONT_DIR}/LICENSE-DejaVu.txt)
