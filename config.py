def can_build(env, platform):
    # Builds everywhere: desktop platforms get native windows,
    # everything else uses the embedded fallback.
    return True


def configure(env):
    pass


def get_doc_classes():
    return [
        "OSWindow",
    ]


def get_doc_path():
    return "doc_classes"
