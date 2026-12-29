# AZ10 vs NotchLC. Drag this file into a TouchDesigner network, right-click the
# DAT it makes and choose Run Script. It builds one component beside itself.
import os
here = me.par.file.eval() if hasattr(me.par, 'file') else ''
if here and not os.path.isabs(here):
    here = os.path.join(project.folder, here)
folder = os.path.dirname(os.path.abspath(here)) if here else ''
if not os.path.isfile(os.path.join(folder, 'az10_compare.py')):
    folder = ui.chooseFolder('Choose the folder that holds az10_compare.py')
if folder:
    import importlib, sys
    # First in line, so another copy of this kit cannot be picked up instead.
    sys.path[:] = [folder] + [p for p in sys.path if p != folder]
    for name in ('az10_metrics', 'az10_report', 'az10_system', 'az10_compare'):
        if name in sys.modules:
            importlib.reload(sys.modules[name])
    import az10_compare
    az10_compare.build(me.parent(), folder.replace('\\', '/'), me.nodeX + 200, me.nodeY)
