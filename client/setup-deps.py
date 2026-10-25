"""Compatibility entry point for the verified dependency installer."""
from pathlib import Path
import runpy

if __name__ == '__main__':
    runpy.run_path(str(Path(__file__).parent / 'scripts/beam/dependencies.py'), run_name='__main__')
