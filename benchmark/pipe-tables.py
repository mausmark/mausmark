"""Write independent near-miss and dense fixtures for the parse-only benchmark.

python3 benchmark/pipe-tables.py .benchmark-cache/pipe-tables
./build.sh bench-ast-batch -- --samples .benchmark-cache/pipe-tables/dense.md
"""
import sys
from pathlib import Path

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
misses = (
    "Project | Status | Owner\n--- | --- | ---x\nThe last cell is not a divider.\n\n"
    "Name | Count | Note\n:--- | ---: | :--!\nA near miss with alignment markers.\n\n"
    "A | B | C\n--- | ---\nA column count mismatch.\n\n"
    "Release notes for the next version\n--- | --- | ---\nThis is not a table header.\n\n"
)
header = "| Name | Status | Owner | Notes |\n| :--- | ---: | :---: | --- |\n"
rows = "".join(f"| item {i} | {i % 100} | team {i % 7} | regular cell text |\n" for i in range(32))
(out / "misleading.md").write_text(misses * 400)
(out / "dense.md").write_text((header + rows + "\n") * 50)
