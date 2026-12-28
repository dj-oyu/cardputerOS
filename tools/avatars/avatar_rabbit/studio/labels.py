"""Blender action ID to MuJoCo take name, including the A02 variant."""
def take_label(code):
    special = {"A02B":"twistHip", "A09":"akimbo", "A11":"bow", "A12":"finish"}
    if code in special:
        return special[code]
    return f"level{int(code[1:])}"
