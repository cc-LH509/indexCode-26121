"""Small file-output helpers shared by the standalone data tools."""
from contextlib import contextmanager
import os
from pathlib import Path
import tempfile


@contextmanager
def output_file(path, overwrite=False, inputs=()):
    """Validate aliases, write beside destination, replace only on success."""
    path = Path(path)
    for source in inputs:
        source = Path(source)
        if path.resolve() == source.resolve() or (
                path.exists() and source.exists() and os.path.samefile(path, source)):
            raise ValueError('Output must differ from input: ' + str(source))
    if (path.exists() or path.is_symlink()) and not overwrite:
        raise ValueError('Output exists; choose another path or use --overwrite: ' + str(path))
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', newline='',
                                         dir=path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            yield stream
        os.replace(str(temporary), str(path))
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()
