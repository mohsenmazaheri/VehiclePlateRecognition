#!/usr/bin/env bash
# Downloads the model runtime and the pretrained vehicle model. Nothing here goes into git.
# Works in Git Bash on Windows and in bash on Linux. Run from anywhere.
#   ONNX Runtime: MIT licence, github.com/microsoft/onnxruntime
#   YOLOX:        Apache-2.0 licence, github.com/Megvii-BaseDetection/YOLOX
#   Vehicle type and colour: Apache-2.0 licence, Intel Open Model Zoo, ONNX version by ailia
#   Plate models: for trials only, see the licence notes in README.md
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ort_version="1.31.1"

case "$(uname -s)" in
    Linux*)
        ort_name="onnxruntime-linux-x64-${ort_version}"
        ort_file="${ort_name}.tgz"
        ort_sha="c849e36a1ef3e22d4ff217b9d1ce4a3cf5b9467b975610913ae959ad5b16bdc9"
        ;;
    MINGW*|MSYS*|CYGWIN*)
        ort_name="onnxruntime-win-x64-${ort_version}"
        ort_file="${ort_name}.zip"
        ort_sha="5869e26bb25314375f2d5ef1877e3ea06b1543d6c710e6e4a1ec2f7177ab4b2c"
        ;;
    *) echo "Unsupported system: $(uname -s)" >&2; exit 1 ;;
esac

fetch() { # url target sha256
    local url="$1" target="$2" sha="$3"
    if [[ ! -f "$target" ]]; then
        mkdir -p "$(dirname "$target")"
        # A server that is busy for a moment must not fail the whole run, so it is asked again, with
        # longer and longer waits. The ::error:: line shows in GitHub Actions which file it was.
        curl --fail --location --silent --show-error --retry 5 --retry-all-errors \
             --output "$target.part" "$url" \
            || { echo "::error::Download failed: $url"; rm -f "$target.part"; exit 1; }
        mv "$target.part" "$target"
    fi
    if [[ -n "$sha" ]]; then
        echo "$sha  $target" | sha256sum --check --quiet || { rm -f "$target"; exit 1; }
    else
        sha256sum "$target"
    fi
}

ort_dir="$root/third_party/$ort_name"
if [[ ! -f "$ort_dir/include/onnxruntime_c_api.h" ]]; then
    archive="$root/third_party/downloads/$ort_file"
    fetch "https://github.com/microsoft/onnxruntime/releases/download/v${ort_version}/${ort_file}" "$archive" "$ort_sha"
    case "$ort_file" in
        # Git Bash does not always ship unzip (the GitHub Windows image dropped it), while Windows has
        # its own tar.exe that reads zip files, and PowerShell as a last resort.
        *.zip)
            win_tar="$(cygpath -u "${SYSTEMROOT:-C:\\Windows}")/System32/tar.exe"
            if command -v unzip > /dev/null; then
                (cd "$root/third_party" && unzip -q -o "downloads/$ort_file")
            elif [[ -x "$win_tar" ]]; then
                (cd "$root/third_party" && "$win_tar" -xf "downloads/$ort_file")
            else
                powershell -NoProfile -Command "Expand-Archive -Force -LiteralPath '$(cygpath -w "$archive")' -DestinationPath '$(cygpath -w "$root/third_party")'"
            fi
            ;;
        *)     tar -xzf "$archive" -C "$root/third_party" ;;
    esac
fi

fetch "https://github.com/Megvii-BaseDetection/YOLOX/releases/download/0.1.1rc0/yolox_s.onnx" \
      "$root/models/yolox_s.onnx" "c5c2d13e59ae883e6af3b45daea64af4833a4951c92d116ec270d9ddbe998063"
fetch "https://raw.githubusercontent.com/Megvii-BaseDetection/YOLOX/main/assets/dog.jpg" \
      "$root/models/samples/dog.jpg" "5a9522051c3cec2bbd2f6323fccba32e8fbf3ddcc2b3e2fd46b04c720bc6f866"

# Light or heavy, and the colour. Optional: without this file both stay empty.
fetch "https://storage.googleapis.com/ailia-models/vehicle-attributes-recognition-barrier/vehicle-attributes-recognition-barrier-0042.onnx" \
      "$root/models/vehicle-attributes-recognition-barrier-0042.onnx" \
      "c9d246ba704850b57e6470e4871d3d0da7d8143273f3ff96c544809260e179ea"

ocr="https://github.com/ankandrew/fast-plate-ocr/releases/download/arg-plates"
fetch "$ocr/cct_s_v2_global.onnx" "$root/models/cct_s_v2_global.onnx" \
      "384bbbd2cea3ef54761d3df70822ef3a349ee1a112aeafddbe0e3ba06bc6e47b"
fetch "$ocr/cct_s_v2_global_plate_config.yaml" "$root/models/cct_s_v2_global_plate_config.yaml" \
      "0335c74a305173bb6f393efed0fde03cadeaa0b649ed8e19f431016d8232d0a6"
# Second Latin reader, an older model of the same project. The two are combined character by character.
fetch "$ocr/cct_s_v1_global.onnx" "$root/models/cct_s_v1_global.onnx" \
      "5c95b3231fff415b05cb48a3a39fab7c009364c2ee441bef092e0162ab75ea74"
fetch "$ocr/cct_s_v1_global_plate_config.yaml" "$root/models/cct_s_v1_global_plate_config.yaml" \
      "8ade332ef026520a3360a7c154cc10be664bee25482f3997bce34a7007b4786e"
fetch "https://github.com/ankandrew/open-image-models/releases/download/assets/yolo-v9-t-640-license-plates-end2end.onnx" \
      "$root/models/yolo-v9-t-640-license-plates-end2end.onnx" ""

# Reader for Iranian plates (Persian digits and letters) from the Platrix project, MIT licence,
# pinned to one revision of https://huggingface.co/Dibachain/Platrix.
platrix="https://huggingface.co/Dibachain/Platrix/resolve/7684c9c53e82d6a4a97e96798b8262d9b713ab37"
fetch "$platrix/ocr_crnn.onnx" "$root/models/platrix_ocr_crnn.onnx" \
      "45f8c45f29eb1ee91f6274cb8d9c328da1a2050ea7d8596bae61f4a6b9f9fb1e"
fetch "$platrix/ocr_crnn.labels.json" "$root/models/platrix_ocr_crnn.labels.json" \
      "65a5b7dcb24234c6ea02cc93d58e8d9ef8e469f670f25f44d6b9cc8b2e2670bc"

# Second reader for Iranian plates: a YOLOv8 model that finds the characters one by one. Its page says
# MIT, but the file itself declares AGPL-3.0 (Ultralytics), so it is for trials only. Pinned to one
# revision of https://huggingface.co/shahriarhd/iranian-car-plate-recognition-yolov8.
finder="https://huggingface.co/shahriarhd/iranian-car-plate-recognition-yolov8/resolve/c9b650edd82507cc7ca2984971858ff1666b9dcc"
fetch "$finder/iran_lpr_yolov8_640.onnx" "$root/models/iran_lpr_yolov8_640.onnx" \
      "548116b7b15a22574fba3598018b9547dd20af95bfb0a622d1843d462a3ba6bd"
fetch "$finder/classes.json" "$root/models/iran_lpr_yolov8.classes.json" \
      "04426fe5c40458e47f15da89e0e53c13cef15188366e692241205c00f824ad54"

echo "ONNX Runtime: $ort_dir"
