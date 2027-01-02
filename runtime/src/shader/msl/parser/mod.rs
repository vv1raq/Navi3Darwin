// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
struct ImageTy {
    sampled: Box<Ty>,
    dim: u32,
    arrayed: bool,
    ms: bool,
    /// 1 = sampled image, 2 = storage image.
    sampled_flag: u32,
    /// SPIR-V image format; Unknown (0) for sampled/storage images.
    format: u32,
    /// 0 = not depth, 1 = depth, 2 = unknown.
    depth: u32,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
enum Ty {
    Void,
    Bool,
    Int(u32, bool),
    Float(u32),
    Vector(Box<Ty>, u32),
    /// Packed vector (MSL packed_floatN/packed_intN...): element, lanes.
    PackedVector(Box<Ty>, u32),
    /// element, columns, rows (column-major)
    Matrix(Box<Ty>, u32, u32),
    /// Packed matrix: element, columns, rows.
    PackedMatrix(Box<Ty>, u32, u32),
    Array(Box<Ty>, u32),
    /// Array with an explicit buffer layout (bool: std140).
    BufArray(Box<Ty>, u32, bool),
    RuntimeArray(Box<Ty>),
    /// Runtime array with an explicit buffer layout (bool: std140).
    BufRuntimeArray(Box<Ty>, bool),
    Struct(u32),
    Image(Box<ImageTy>),
    SampledImage(Box<Ty>),
    Sampler,
    Ptr(Box<Ty>, u32),
    Function(Box<Ty>, Vec<Ty>),
}

impl Ty {
    fn scalar_int(signed: bool) -> Ty {
        Ty::Int(32, signed)
    }
    fn f32() -> Ty {
        Ty::Float(32)
    }
    fn vec(elem: Ty, n: u32) -> Ty {
        Ty::Vector(Box::new(elem), n)
    }
    fn packed_vec(elem: Ty, n: u32) -> Ty {
        Ty::PackedVector(Box::new(elem), n)
    }
    fn as_vector(&self) -> Option<(&Ty, u32, bool)> {
        match self {
            Ty::Vector(e, n) => Some((e.as_ref(), *n, false)),
            Ty::PackedVector(e, n) => Some((e.as_ref(), *n, true)),
            _ => None,
        }
    }
    fn as_matrix(&self) -> Option<(&Ty, u32, u32, bool)> {
        match self {
            Ty::Matrix(e, c, r) => Some((e.as_ref(), *c, *r, false)),
            Ty::PackedMatrix(e, c, r) => Some((e.as_ref(), *c, *r, true)),
            _ => None,
        }
    }
    fn is_packed(&self) -> bool {
        matches!(self, Ty::PackedVector(..) | Ty::PackedMatrix(..))
    }
    fn unpacked_equiv(&self) -> Ty {
        match self {
            Ty::PackedVector(e, n) => Ty::Vector(e.clone(), *n),
            Ty::PackedMatrix(e, c, r) => Ty::Matrix(e.clone(), *c, *r),
            other => other.clone(),
        }
    }
}

#[derive(Clone, Debug)]
struct FieldDef {
    name: String,
    ty: Ty,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
struct StructDef {
    name: String,
    fields: Vec<FieldDef>,
}

#[derive(Clone, Debug)]
enum AttrArg {
    Num(u32),
    Ident(String),
}

#[derive(Clone, Debug)]
struct Attr {
    name: String,
    args: Vec<AttrArg>,
}

#[derive(Clone, Debug)]
struct Param {
    name: String,
    ty: Ty,
    is_ref: bool,
    space: Option<u32>,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
struct FnDef {
    name: String,
    stage: Option<Stage>,
    ret: Ty,
    params: Vec<Param>,
    body: Option<Stmt>,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
enum TemplateParam {
    Type(String),
    Value(Ty, String),
}

#[derive(Clone, Debug, PartialEq)]
enum TemplateArg {
    Type(Ty),
    Value(i64),
    DependentValue(String),
}

#[derive(Clone, Debug)]
struct TemplateFuncDef {
    params: Vec<TemplateParam>,
    func: FnDef,
}

#[derive(Clone, Debug)]
struct TemplateStructDef {
    pattern: Option<Vec<TemplateArg>>,
    params: Vec<TemplateParam>,
    name: String,
    fields: Vec<FieldDef>,
}

#[derive(Clone, Debug)]
struct GlobalVar {
    name: String,
    ty: Ty,
    space: Option<u32>,
    init: Option<Expr>,
    attrs: Vec<Attr>,
    is_const: bool,
}

#[derive(Clone, Debug)]
struct Module {
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
}

// ---------------------------------------------------------------------------
// AST
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum BinOp {
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    And,
    Or,
    BitAnd,
    BitOr,
    BitXor,
    Shl,
    Shr,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum AssignOp {
    Assign,
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    And,
    Or,
    Xor,
    Shl,
    Shr,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum UnOp {
    Neg,
    Plus,
    Not,
    BitNot,
    PreInc,
    PreDec,
    PostInc,
    PostDec,
    Deref,
    AddrOf,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum CastKind {
    Convert,
    Bitcast,
}

#[derive(Clone, Debug)]
enum Expr {
    IntLit(u64, Option<char>),
    FloatLit(f64, Option<char>),
    BoolLit(bool),
    Ident(String),
    Unary(UnOp, Box<Expr>),
    Binary(BinOp, Box<Expr>, Box<Expr>),
    Assign(AssignOp, Box<Expr>, Box<Expr>),
    Ternary(Box<Expr>, Box<Expr>, Box<Expr>),
    Call(Box<Expr>, Vec<Expr>),
    Construct(Ty, Vec<Expr>),
    Cast(Ty, Box<Expr>, CastKind),
    Member(Box<Expr>, String, bool),
    Index(Box<Expr>, Box<Expr>),
    InitList(Vec<Expr>),
    /// `a, b` in a `for` step.
    Comma(Vec<Expr>),
    /// `name<T, ...>(args)` with explicit template type arguments.
    TemplateCall(String, Vec<Ty>, Vec<Expr>),
}

#[derive(Clone, Debug)]
struct SwitchCase {
    values: Vec<Expr>, // empty means default
    body: Vec<Stmt>,
}

#[derive(Clone, Debug)]
enum Stmt {
    Block(Vec<Stmt>),
    /// `T a, b;` declares into the enclosing scope, unlike a block.
    DeclGroup(Vec<Stmt>),
    Decl(Ty, String, Option<Expr>),
    Expr(Expr),
    If(Expr, Box<Stmt>, Option<Box<Stmt>>),
    For(Option<Box<Stmt>>, Option<Expr>, Option<Expr>, Box<Stmt>),
    While(Expr, Box<Stmt>),
    DoWhile(Box<Stmt>, Expr),
    Switch(Expr, Vec<SwitchCase>),
    Break,
    Continue,
    Return(Option<Expr>),
    Discard,
    DeclAuto(String, Expr),
    Empty,
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

fn parse_module(source: &str) -> Result<Module, String> {
    let (clean, defs) = preprocess(source)?;
    let toks = lex(&clean, &defs, 0)?;
    let mut p = Parser::new(toks);
    p.parse_items()?;
    let module = Module {
        structs: p.structs,
        struct_names: p.struct_names,
        funcs: p.funcs,
        globals: p.globals,
        template_funcs: p.template_funcs,
        template_structs: p.template_structs,
    };
    validate_semantics(&module)?;
    Ok(module)
}

/// Drop user `namespace X { ... }` wrappers and `X::` qualifiers. Names that
/// collide across namespaces are then reported as duplicate definitions.
fn flatten_namespaces(toks: &mut Vec<(Tok, Span)>) {
    let ident = |t: &Tok| match t {
        Tok::Ident(s) => Some(s.clone()),
        _ => None,
    };
    let mut names = HashSet::new();
    let mut drop = vec![false; toks.len()];
    let mut braces: Vec<bool> = Vec::new();
    let mut i = 0;
    while i < toks.len() {
        if ident(&toks[i].0).as_deref() == Some("namespace")
            && i + 2 < toks.len()
            && matches!(toks[i + 2].0, Tok::Op("{"))
            && (i == 0 || ident(&toks[i - 1].0).as_deref() != Some("using"))
        {
            if let Some(n) = ident(&toks[i + 1].0) {
                names.insert(n);
                drop[i..i + 3].fill(true);
                braces.push(true);
                i += 3;
                continue;
            }
        }
        match toks[i].0 {
            Tok::Op("{") => braces.push(false),
            Tok::Op("}") => drop[i] = braces.pop() == Some(true),
            _ => {}
        }
        i += 1;
    }
    for i in 0..toks.len().saturating_sub(1) {
        if matches!(toks[i + 1].0, Tok::Op("::")) && ident(&toks[i].0).is_some_and(|n| names.contains(&n)) {
            drop[i] = true;
            drop[i + 1] = true;
        }
    }
    let mut it = drop.into_iter();
    toks.retain(|_| !it.next().unwrap_or(false));
}

/// Parse a built-in expression used to expand a library function.
fn parse_snippet(src: &str) -> Result<Expr, String> {
    let (clean, defs) = preprocess(src)?;
    let mut p = Parser::new(lex(&clean, &defs, 0)?);
    p.parse_expr()
}

#[derive(Clone)]
struct Parser {
    const_locals: HashSet<String>,
    template_extent_names: HashMap<u32, Expr>,
    namespace_aliases: HashMap<String, String>,
    using_names: HashMap<String, String>,
    using_namespaces: Vec<(String, String)>,
    local_names: HashSet<String>,
    local_types: HashMap<String, Ty>,
    namespace: Vec<String>,
    toks: Vec<(Tok, Span)>,
    pos: usize,
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    type_aliases: HashMap<String, Ty>,
    enum_values: HashMap<String, i64>,
    template_params: HashSet<String>,
    template_param_map: HashMap<String, Ty>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
}

impl Parser {
    fn new(toks: Vec<(Tok, Span)>) -> Self {
        Parser {
            const_locals: HashSet::new(),
            template_extent_names: HashMap::new(),
            namespace_aliases: HashMap::new(),
            using_names: HashMap::new(),
            using_namespaces: Vec::new(),
            local_names: HashSet::new(),
            local_types: HashMap::new(),
            namespace: Vec::new(),
            toks,
            pos: 0,
            structs: Vec::new(),
            struct_names: HashMap::new(),
            funcs: Vec::new(),
            globals: Vec::new(),
            type_aliases: HashMap::new(),
            enum_values: HashMap::new(),
            template_params: HashSet::new(),
            template_param_map: HashMap::new(),
            template_funcs: Vec::new(),
            template_structs: Vec::new(),
        }
    }
}

const STORAGE_UNIFORM: u32 = 2;
const STORAGE_WORKGROUP: u32 = 4;
const STORAGE_FUNCTION: u32 = 7;
const STORAGE_STORAGE_BUFFER: u32 = 12;

#[derive(Clone, Debug)]
struct ParsedType {
    ty: Ty,
    is_ref: bool,
    space: Option<u32>,
}

#[derive(Clone, Copy, Debug, Default)]
struct Quals {
    stage: Option<Stage>,
    space: Option<u32>,
    is_const: bool,
    constexpr: bool,
}

fn tok_desc(t: &Tok) -> String {
    match t {
        Tok::Ident(s) => format!("identifier `{s}`"),
        Tok::Int(v, _) => format!("integer literal `{v}`"),
        Tok::Float(v, _) => format!("float literal `{v}`"),
        Tok::Op(o) => format!("`{o}`"),
        Tok::Eof => "end of file".into(),
    }
}

include!("parse_items.rs");
include!("parse_types.rs");
include!("parse_expr.rs");
include!("helpers.rs");
