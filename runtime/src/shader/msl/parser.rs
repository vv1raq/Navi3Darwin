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

#[derive(Clone, Debug)]
enum TemplateArg {
    Type(Ty),
    Value(i64),
}

#[derive(Clone, Debug)]
struct TemplateFuncDef {
    params: Vec<TemplateParam>,
    func: FnDef,
}

#[derive(Clone, Debug)]
struct TemplateStructDef {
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
}

#[derive(Clone, Debug)]
struct SwitchCase {
    values: Vec<Expr>, // empty means default
    body: Vec<Stmt>,
}

#[derive(Clone, Debug)]
enum Stmt {
    Block(Vec<Stmt>),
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
    let mut p = Parser {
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
    };
    p.parse_items()?;
    Ok(Module {
        structs: p.structs,
        struct_names: p.struct_names,
        funcs: p.funcs,
        globals: p.globals,
        template_funcs: p.template_funcs,
        template_structs: p.template_structs,
    })
}

struct Parser {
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

impl Parser {
    fn peek(&self) -> &Tok {
        let i = self.pos.min(self.toks.len().saturating_sub(1));
        &self.toks[i].0
    }
    fn peek_span(&self) -> Span {
        let i = self.pos.min(self.toks.len().saturating_sub(1));
        self.toks[i].1
    }
    fn peek_n(&self, n: usize) -> &Tok {
        let i = (self.pos + n).min(self.toks.len().saturating_sub(1));
        &self.toks[i].0
    }
    fn bump(&mut self) -> Tok {
        let t = self.peek().clone();
        if self.pos + 1 < self.toks.len() {
            self.pos += 1;
        }
        t
    }
    fn err<T>(&self, msg: impl Into<String>) -> Result<T, String> {
        let sp = self.peek_span();
        let found = tok_desc(self.peek());
        Err(format!("{}:{}: {} (found {found})", sp.line, sp.col, msg.into()))
    }
    fn err_here<T>(&self, sp: Span, msg: impl Into<String>) -> Result<T, String> {
        Err(format!("{}:{}: {}", sp.line, sp.col, msg.into()))
    }
    fn at_op(&self, s: &str) -> bool {
        matches!(self.peek(), Tok::Op(o) if *o == s)
    }
    fn at_op_n(&self, n: usize, s: &str) -> bool {
        matches!(self.peek_n(n), Tok::Op(o) if *o == s)
    }
    fn eat_op(&mut self, s: &str) -> bool {
        if self.at_op(s) {
            self.pos += 1;
            true
        } else {
            false
        }
    }
    fn expect_op(&mut self, s: &str) -> Result<(), String> {
        if self.eat_op(s) {
            Ok(())
        } else {
            self.err(format!("expected `{s}`"))
        }
    }
    fn at_ident(&self, name: &str) -> bool {
        matches!(self.peek(), Tok::Ident(s) if s == name)
    }
    fn eat_ident_kw(&mut self, name: &str) -> bool {
        if self.at_ident(name) {
            self.pos += 1;
            true
        } else {
            false
        }
    }
    fn expect_ident(&mut self) -> Result<String, String> {
        match self.peek().clone() {
            Tok::Ident(s) => {
                self.pos += 1;
                Ok(s)
            }
            _ => self.err("expected identifier"),
        }
    }
    fn expect_eof(&self) -> Result<(), String> {
        if matches!(self.peek(), Tok::Eof) {
            Ok(())
        } else {
            self.err("unexpected token after top-level declarations")
        }
    }
    fn skip_to_semi(&mut self) -> Result<(), String> {
        loop {
            match self.peek() {
                Tok::Eof => return self.err("expected `;` before end of file"),
                Tok::Op(";") => {
                    self.pos += 1;
                    return Ok(());
                }
                _ => {
                    self.pos += 1;
                }
            }
        }
    }

    fn parse_quals(&mut self) -> Result<Quals, String> {
        let mut q = Quals::default();
        loop {
            if let Tok::Ident(s) = self.peek().clone() {
                match s.as_str() {
                    "vertex" | "fragment" | "kernel" | "object" | "mesh" | "tile"
                    | "raygeneration" | "intersection" | "anyhit" | "closesthit" | "miss"
                    | "callable" | "task" => {
                        let st = match s.as_str() {
                            "vertex" => Stage::Vertex,
                            "fragment" => Stage::Fragment,
                            "kernel" => Stage::Kernel,
                            "object" | "task" => Stage::Object,
                            "mesh" => Stage::Mesh,
                            "tile" => Stage::Tile,
                            "raygeneration" => Stage::RayGeneration,
                            "intersection" => Stage::Intersection,
                            "anyhit" => Stage::AnyHit,
                            "closesthit" => Stage::ClosestHit,
                            "miss" => Stage::Miss,
                            "callable" => Stage::Callable,
                            _ => Stage::Kernel,
                        };
                        if q.stage.is_some() {
                            return self.err("conflicting stage qualifiers (only one stage qualifier is allowed)");
                        }
                        q.stage = Some(st);
                        self.pos += 1;
                    }
                    "device" => {
                        q.space = Some(STORAGE_STORAGE_BUFFER);
                        self.pos += 1;
                    }
                    "constant" => {
                        q.space = Some(STORAGE_UNIFORM);
                        self.pos += 1;
                    }
                    "thread" => {
                        q.space = Some(STORAGE_FUNCTION);
                        self.pos += 1;
                    }
                    "threadgroup" => {
                        q.space = Some(4);
                        self.pos += 1;
                    }
                    "const" => {
                        q.is_const = true;
                        self.pos += 1;
                    }
                    "constexpr" => {
                        q.constexpr = true;
                        q.is_const = true;
                        self.pos += 1;
                    }
                    "inline" | "static" | "extern" | "volatile" => {
                        self.pos += 1;
                    }
                    _ => break,
                }
            } else {
                break;
            }
        }
        Ok(q)
    }

    fn parse_items(&mut self) -> Result<(), String> {
        loop {
            if matches!(self.peek(), Tok::Eof) {
                break;
            }
            if self.eat_op(";") {
                continue;
            }
            if self.at_ident("static_assert") {
                self.parse_static_assert()?;
                continue;
            }
            if self.at_ident("enum") {
                self.parse_enum()?;
                continue;
            }
            if self.at_ident("struct") {
                self.parse_struct()?;
                continue;
            }
            if self.at_ident("using") {
                self.pos += 1; // using
                // Support: using Alias = Type;
                let alias = self.expect_ident()?;
                if self.eat_op("=") {
                    let pty = self.parse_type(None)?;
                    let mut ty = pty.ty;
                    let dims = self.parse_array_dims()?;
                    for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                    self.expect_op(";")?;
                    // Store type alias by synthesizing a single-field-less mapping via struct_names? No.
                    // Simpler: register as a struct alias is not right. Keep a type alias map.
                    self.type_aliases.insert(alias, ty);
                    continue;
                } else {
                    // using namespace ...; or other forms - skip
                    // backtrack name token was consumed; just skip to semicolon
                    // (name already consumed, but that's ok for skip)
                    while !self.at_op(";") && !matches!(self.peek(), Tok::Eof) { self.pos += 1; }
                    self.expect_op(";")?;
                    continue;
                }
            }
            if self.at_ident("typedef") {
                self.pos += 1; // typedef
                let pty = self.parse_type(None)?;
                let mut ty = pty.ty;
                let name_alias = self.expect_ident()?;
                let dims = self.parse_array_dims()?;
                for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                self.expect_op(";")?;
                self.type_aliases.insert(name_alias, ty);
                continue;
            }
            if self.at_ident("template") {
                self.parse_template_decl()?;
                continue;
            }
            let quals = self.parse_quals()?;
            let pty = self.parse_type(quals.space)?;
            let name = self.expect_ident()?;
            if self.at_op("(") {
                self.parse_function(quals, pty, name)?;
            } else {
                self.parse_global(quals, pty, name)?;
            }
        }
        self.expect_eof()
    }

    fn parse_template_decl(&mut self) -> Result<(), String> {
        self.pos += 1; // template
        self.expect_op("<")?;
        let mut params: Vec<TemplateParam> = Vec::new();
        if !self.at_op(">") {
            loop {
                if self.at_ident("typename") || self.at_ident("class") {
                    self.pos += 1;
                    let name = self.expect_ident()?;
                    params.push(TemplateParam::Type(name));
                } else {
                    // Non-type template parameter: type name
                    let pty = self.parse_type(None)?;
                    let name = self.expect_ident()?;
                    params.push(TemplateParam::Value(pty.ty, name));
                }
                if self.eat_op(",") {
                    if self.at_op(">") { break; }
                    continue;
                }
                break;
            }
        }
        self.expect_op(">")?;

        // Set template param map so types can resolve during parse.
        let old_map = self.template_param_map.clone();
        let old_set = self.template_params.clone();
        self.template_param_map.clear();
        self.template_params.clear();
        for (i, p) in params.iter().enumerate() {
            match p {
                TemplateParam::Type(name) => {
                    self.template_params.insert(name.clone());
                    self.template_param_map.insert(name.clone(), Ty::Struct(0xFFFF_0000 + i as u32));
                }
                TemplateParam::Value(_, name) => {
                    // Non-type params are referenced as identifiers in const exprs; handle by enum_values? 
                    // Store a sentinel in enum_values is not right for runtime values. We only support use in array sizes
                    // via a name lookup in parse_const_u32; easiest to skip for now.
                    self.template_params.insert(name.clone());
                }
            }
        }

        // Parse the templated declaration.
        let res = (|| -> Result<(), String> {
            if self.at_ident("struct") {
                // Parse struct but capture as template struct.
                self.pos += 1;
                let name = self.expect_ident()?;
                let mut fields = Vec::new();
                if self.eat_op("{") {
                    while !self.at_op("}") {
                        let field_attrs = self.parse_attrs()?;
                        let pty = self.parse_type(None)?;
                        let fname = self.expect_ident()?;
                        let dims = self.parse_array_dims()?;
                        let mut ty = pty.ty.clone();
                        for d in dims.into_iter().rev() {
                            ty = Ty::Array(Box::new(ty), d);
                        }
                        let mut fattrs = field_attrs;
                        fattrs.extend(self.parse_attrs()?);
                        self.expect_op(";")?;
                        fields.push(FieldDef { name: fname, ty, attrs: fattrs });
                    }
                    self.expect_op("}")?;
                }
                self.expect_op(";")?;
                self.template_structs.push(TemplateStructDef { params: params.clone(), name, fields });
                return Ok(());
            }

            // Function template.
            let quals = self.parse_quals()?;
            let pty = self.parse_type(quals.space)?;
            let name = self.expect_ident()?;
            if !self.at_op("(") {
                return Err("template variable declarations are not supported".into());
            }
            // Parse function into a temporary func using existing machinery.
            let before_funcs = self.funcs.len();
            self.parse_function(quals, pty, name)?;
            if self.funcs.len() != before_funcs + 1 {
                return Err("internal error: template function parse did not produce one function".into());
            }
            let func = self.funcs.pop().unwrap();
            self.template_funcs.push(TemplateFuncDef { params: params.clone(), func });
            Ok(())
        })();

        self.template_param_map = old_map;
        self.template_params = old_set;
        res
    }

    fn parse_static_assert(&mut self) -> Result<(), String> {
        let sp = self.peek_span();
        self.pos += 1; // static_assert
        self.expect_op("(")?;
        let cond = self.parse_const_i64()?;
        if cond == 0 {
            return self.err_here(sp, "static_assert failed");
        }
        if self.eat_op(",") {
            // Skip the optional message expression (strings are not tokenized).
            let mut depth = 0i32;
            while !matches!(self.peek(), Tok::Eof) {
                if self.at_op("(") || self.at_op("[") || self.at_op("{") {
                    depth += 1;
                } else if self.at_op(")") || self.at_op("]") || self.at_op("}") {
                    if depth == 0 && self.at_op(")") {
                        break;
                    }
                    depth -= 1;
                }
                self.pos += 1;
            }
        }
        self.expect_op(")")?;
        self.expect_op(";")?;
        Ok(())
    }

    fn parse_enum(&mut self) -> Result<(), String> {
        self.pos += 1; // enum
        let is_scoped = self.at_ident("class") || self.at_ident("struct");
        if is_scoped {
            self.pos += 1;
        }
        let ename = match self.peek().clone() {
            Tok::Ident(_) if !self.at_ident("enum") => Some(self.expect_ident()?),
            _ => None,
        };
        if self.eat_op(":") {
            // Optional underlying type.
            let _ = self.parse_type(None)?;
        }
        self.expect_op("{")?;
        let mut next_val: i64 = 0;
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err("unterminated enum (missing `}`)");
            }
            let vname = self.expect_ident()?;
            let val = if self.eat_op("=") {
                self.parse_const_i64()?
            } else {
                next_val
            };
            next_val = val.wrapping_add(1);
            if let Some(en) = &ename {
                self.enum_values.insert(format!("{en}::{vname}"), val);
            }
            if !is_scoped {
                self.enum_values.insert(vname.clone(), val);
            }
            if self.eat_op(",") {
                if self.at_op("}") {
                    break;
                }
                continue;
            }
            break;
        }
        self.expect_op("}")?;
        let _ = self.eat_op(";");
        if let Some(en) = ename {
            // Accept the enum name as a type in declarations (represented as int).
            self.type_aliases.insert(en, Ty::Int(32, true));
        }
        Ok(())
    }

    fn parse_struct(&mut self) -> Result<(), String> {
        self.pos += 1; // struct
        let name = self.expect_ident()?;
        if self.struct_names.contains_key(&name) {
            return self.err(format!("duplicate struct `{name}`"));
        }
        self.expect_op("{")?;
        let mut fields = Vec::new();
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err(format!("unterminated struct `{name}` (missing `}}`)"));
            }
            let q = self.parse_quals()?;
            if q.stage.is_some() {
                return self.err("stage qualifier is not valid on a struct field");
            }
            let pty = self.parse_type(q.space)?;
            if pty.ty == Ty::Void {
                return self.err(format!("struct `{name}` field cannot have type void"));
            }
            let fname = self.expect_ident()?;
            let mut ty = pty.ty;
            let dims = self.parse_array_dims()?;
            for d in dims.into_iter().rev() {
                ty = Ty::Array(Box::new(ty), d);
            }
            let attrs = self.parse_attrs()?;
            self.expect_op(";")?;
            fields.push(FieldDef {
                name: fname,
                ty,
                attrs,
            });
        }
        self.expect_op("}")?;
        let _ = self.eat_op(";");
        let id = self.structs.len() as u32;
        self.structs.push(StructDef { name: name.clone(), fields });
        self.struct_names.insert(name, id);
        Ok(())
    }

    fn parse_function(&mut self, quals: Quals, ret: ParsedType, name: String) -> Result<(), String> {
        if ret.is_ref {
            return self.err(format!("function `{name}` cannot return a reference"));
        }
        self.expect_op("(")?;
        let mut params = Vec::new();
        if !self.at_op(")") {
            loop {
                if self.at_op(")") {
                    break;
                }
                let pq = self.parse_quals()?;
                if pq.stage.is_some() {
                    return self.err(format!("stage qualifier is not valid on parameter of `{name}`"));
                }
                let pty = self.parse_type(pq.space)?;
                if pty.ty == Ty::Void && params.is_empty() && self.at_op(")") {
                    break;
                }
                let pname = self.expect_ident()?;
                let mut ty = pty.ty;
                let dims = self.parse_array_dims()?;
                for d in dims.into_iter().rev() {
                    ty = Ty::Array(Box::new(ty), d);
                }
                let attrs = self.parse_attrs()?;
                params.push(Param {
                    name: pname,
                    ty,
                    is_ref: pty.is_ref,
                    space: pty.space,
                    attrs,
                });
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
        }
        self.expect_op(")")?;
        let attrs = self.parse_attrs()?;
        let body = if self.eat_op("{") {
            self.pos -= 1;
            Some(self.parse_block()?)
        } else {
            self.expect_op(";")?;
            None
        };
        let f = FnDef {
            name: name.clone(),
            stage: quals.stage,
            ret: ret.ty,
            params,
            body,
            attrs,
        };
        // Allow overloads: same name is fine if parameter types differ.
        let mut replaced_proto = false;
        let mut push_new = true;
        for existing in self.funcs.iter_mut().filter(|x| x.name == name) {
            let same_sig = existing.params.len() == f.params.len()
                && existing
                    .params
                    .iter()
                    .zip(f.params.iter())
                    .all(|(a, b)| a.ty == b.ty && a.is_ref == b.is_ref);
            if same_sig {
                if existing.body.is_some() && f.body.is_some() {
                    return self.err(format!("duplicate definition of function `{name}`"));
                }
                if existing.body.is_none() {
                    *existing = f.clone();
                }
                replaced_proto = true;
                push_new = false;
                break;
            }
        }
        if !replaced_proto && push_new {
            let exists_same_sig = self.funcs.iter().any(|x| {
                x.name == name
                    && x.params.len() == f.params.len()
                    && x.params.iter().zip(f.params.iter()).all(|(a,b)| a.ty == b.ty && a.is_ref == b.is_ref)
            });
            if !exists_same_sig {
                self.funcs.push(f);
            }
        }
        Ok(())
    }

    fn parse_global(&mut self, quals: Quals, pty: ParsedType, name: String) -> Result<(), String> {
        let mut ty = pty.ty.clone();
        let dims = self.parse_array_dims()?;
        for d in dims.into_iter().rev() {
            ty = Ty::Array(Box::new(ty), d);
        }
        let attrs = self.parse_attrs()?;
        let init = if self.eat_op("=") {
            Some(self.parse_assign()?)
        } else {
            None
        };
        let space = quals.space;
        let is_resource_binding = attrs.iter().any(|a| matches!(a.name.as_str(), "buffer" | "texture" | "sampler"));
        let is_const_global = ((quals.is_const || quals.constexpr)
            && (space.is_none() || space == Some(STORAGE_UNIFORM) || space == Some(STORAGE_FUNCTION)))
            || (init.is_some()
                && !is_resource_binding
                && matches!(space, None | Some(STORAGE_UNIFORM) | Some(STORAGE_FUNCTION)));
        if is_const_global {
            let init = init.ok_or_else(|| format!("constant global `{name}` requires an initializer"))?;
            self.globals.push(GlobalVar {
                name: name.clone(),
                ty,
                space,
                init: Some(init),
                attrs,
                is_const: true,
            });
        } else {
            match space {
                Some(STORAGE_WORKGROUP) | Some(STORAGE_STORAGE_BUFFER) | Some(STORAGE_UNIFORM) => {
                    self.globals.push(GlobalVar {
                        name: name.clone(),
                        ty,
                        space,
                        init,
                        attrs,
                        is_const: false,
                    });
                }
                _ => {
                    return Err(format!(
                        "global variable `{name}` is not supported; only constant, threadgroup, device, or constant-address-space globals are accepted"
                    ));
                }
            }
        }
        // Extra declarators (rare).
        while self.eat_op(",") {
            let n2 = self.expect_ident()?;
            let d2 = self.parse_array_dims()?;
            let mut t2 = pty.ty.clone();
            for d in d2.into_iter().rev() {
                t2 = Ty::Array(Box::new(t2), d);
            }
            let a2 = self.parse_attrs()?;
            let i2 = if self.eat_op("=") { Some(self.parse_assign()?) } else { None };
            let is_const2 = (quals.is_const || quals.constexpr)
                && (quals.space.is_none() || quals.space == Some(STORAGE_UNIFORM) || quals.space == Some(STORAGE_FUNCTION));
            if is_const2 {
                let i2 = i2.ok_or_else(|| format!("constant global `{n2}` requires an initializer"))?;
                self.globals.push(GlobalVar { name: n2, ty: t2, space: quals.space, init: Some(i2), attrs: a2, is_const: true });
            } else {
                match quals.space {
                    Some(STORAGE_WORKGROUP) | Some(STORAGE_STORAGE_BUFFER) | Some(STORAGE_UNIFORM) => {
                        self.globals.push(GlobalVar { name: n2, ty: t2, space: quals.space, init: i2, attrs: a2, is_const: false });
                    }
                    _ => return Err(format!("global variable `{n2}` is not supported; only constant, threadgroup, device, or constant-address-space globals are accepted")),
                }
            }
        }
        self.expect_op(";")?;
        Ok(())
    }

    fn parse_array_dims(&mut self) -> Result<Vec<u32>, String> {
        let mut dims = Vec::new();
        // `[[...]]` after a declarator is an MSL attribute, not an array bound.
        while self.at_op("[") && !self.at_op_n(1, "[") {
            self.pos += 1;
            let n = self.parse_const_u32()?;
            self.expect_op("]")?;
            dims.push(n);
        }
        Ok(dims)
    }

    fn parse_const_u32(&mut self) -> Result<u32, String> {
        let v = self.parse_const_expr()?;
        u32::try_from(v).map_err(|_| format!("constant value {v} is out of range"))
    }

    fn parse_const_expr(&mut self) -> Result<i64, String> {
        let v = self.parse_const_i64()?;
        if v < 0 {
            return Err(format!("negative size {v} is not allowed"));
        }
        Ok(v)
    }

    fn parse_const_i64(&mut self) -> Result<i64, String> {
        self.parse_const_binary(0)
    }

    fn eval_const_expr_i64(&self, e: &Expr, depth: u32) -> Result<i64, String> {
        if depth > 32 {
            return Err("constant expression is too deep".into());
        }
        match e {
            Expr::IntLit(v, _) => i64::try_from(*v).or_else(|_| Ok(*v as i64)),
            Expr::BoolLit(v) => Ok(if *v { 1 } else { 0 }),
            Expr::Ident(name) => {
                if name == "true" { return Ok(1); }
                if name == "false" { return Ok(0); }
                if let Some(v) = memory_order_value(name) { return Ok(v); }
                if let Some(&v) = self.enum_values.get(name) { return Ok(v); }
                if let Some(g) = self.globals.iter().find(|g| g.name == *name && g.is_const) {
                    if let Some(init) = &g.init {
                        return self.eval_const_expr_i64(init, depth + 1);
                    }
                }
                Err(format!("expected constant integer expression, found identifier `{name}`"))
            }
            Expr::Unary(op, inner) => {
                let v = self.eval_const_expr_i64(inner, depth + 1)?;
                Ok(match op {
                    UnOp::Neg => v.wrapping_neg(),
                    UnOp::Plus => v,
                    UnOp::Not => if v == 0 { 1 } else { 0 },
                    UnOp::BitNot => !v,
                    _ => return Err("unsupported operator in constant expression".into()),
                })
            }
            Expr::Binary(op, a, b) => {
                let l = self.eval_const_expr_i64(a, depth + 1)?;
                let r = self.eval_const_expr_i64(b, depth + 1)?;
                Ok(match op {
                    BinOp::Add => l.wrapping_add(r),
                    BinOp::Sub => l.wrapping_sub(r),
                    BinOp::Mul => l.wrapping_mul(r),
                    BinOp::Div => { if r == 0 { return Err("division by zero in constant expression".into()); } l / r }
                    BinOp::Mod => { if r == 0 { return Err("modulo by zero in constant expression".into()); } l % r }
                    BinOp::Shl => l.wrapping_shl((r & 63) as u32),
                    BinOp::Shr => l.wrapping_shr((r & 63) as u32),
                    BinOp::Lt => (l < r) as i64,
                    BinOp::Le => (l <= r) as i64,
                    BinOp::Gt => (l > r) as i64,
                    BinOp::Ge => (l >= r) as i64,
                    BinOp::Eq => (l == r) as i64,
                    BinOp::Ne => (l != r) as i64,
                    BinOp::BitAnd => l & r,
                    BinOp::BitXor => l ^ r,
                    BinOp::BitOr => l | r,
                    BinOp::And => ((l != 0) && (r != 0)) as i64,
                    BinOp::Or => ((l != 0) || (r != 0)) as i64,
                })
            }
            Expr::Cast(_, inner, _) => self.eval_const_expr_i64(inner, depth + 1),
            Expr::Construct(_, args) if args.len() == 1 => self.eval_const_expr_i64(&args[0], depth + 1),
            _ => Err("expected constant integer expression".into()),
        }
    }

    fn parse_const_binary(&mut self, level: usize) -> Result<i64, String> {
        if level >= 10 {
            return self.parse_const_unary();
        }
        let mut lhs = self.parse_const_binary(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => "||",
                (1, Tok::Op("&&")) => "&&",
                (2, Tok::Op("|")) => "|",
                (3, Tok::Op("^")) => "^",
                (4, Tok::Op("&")) => "&",
                (5, Tok::Op("==")) => "==",
                (5, Tok::Op("!=")) => "!=",
                (6, Tok::Op("<")) => "<",
                (6, Tok::Op("<=")) => "<=",
                (6, Tok::Op(">")) => ">",
                (6, Tok::Op(">=")) => ">=",
                (7, Tok::Op("<<")) => "<<",
                (7, Tok::Op(">>")) => ">>",
                (8, Tok::Op("+")) => "+",
                (8, Tok::Op("-")) => "-",
                (9, Tok::Op("*")) => "*",
                (9, Tok::Op("/")) => "/",
                (9, Tok::Op("%")) => "%",
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_const_binary(level + 1)?;
            lhs = match op {
                "||" => i64::from(lhs != 0 || rhs != 0),
                "&&" => i64::from(lhs != 0 && rhs != 0),
                "|" => lhs | rhs,
                "^" => lhs ^ rhs,
                "&" => lhs & rhs,
                "==" => i64::from(lhs == rhs),
                "!=" => i64::from(lhs != rhs),
                "<" => i64::from(lhs < rhs),
                "<=" => i64::from(lhs <= rhs),
                ">" => i64::from(lhs > rhs),
                ">=" => i64::from(lhs >= rhs),
                "<<" => lhs.wrapping_shl((rhs & 63) as u32),
                ">>" => lhs.wrapping_shr((rhs & 63) as u32),
                "+" => lhs.checked_add(rhs).ok_or("constant expression overflow")?,
                "-" => lhs.checked_sub(rhs).ok_or("constant expression overflow")?,
                "*" => lhs.checked_mul(rhs).ok_or("constant expression overflow")?,
                "/" => {
                    if rhs == 0 {
                        return Err("division by zero in constant expression".into());
                    }
                    lhs.wrapping_div(rhs)
                }
                "%" => {
                    if rhs == 0 {
                        return Err("modulo by zero in constant expression".into());
                    }
                    lhs.wrapping_rem(rhs)
                }
                _ => unreachable!(),
            };
        }
        Ok(lhs)
    }

    fn parse_const_unary(&mut self) -> Result<i64, String> {
        if self.eat_op("-") {
            return Ok(self.parse_const_unary()?.wrapping_neg());
        }
        if self.eat_op("+") {
            return self.parse_const_unary();
        }
        if self.eat_op("!") {
            return Ok(i64::from(self.parse_const_unary()? == 0));
        }
        if self.eat_op("~") {
            return Ok(!self.parse_const_unary()?);
        }
        if self.at_op("(") {
            self.pos += 1;
            let v = self.parse_const_i64()?;
            self.expect_op(")")?;
            return Ok(v);
        }
        match self.peek().clone() {
            Tok::Int(v, _) => {
                self.pos += 1;
                i64::try_from(v).map_err(|_| format!("integer literal {v} is too large"))
            }
            Tok::Ident(name) => {
                if name == "true" {
                    self.pos += 1;
                    return Ok(1);
                }
                if name == "false" {
                    self.pos += 1;
                    return Ok(0);
                }
                if name == "sizeof" || name == "alignof" {
                    let is_align = name == "alignof";
                    self.pos += 1;
                    self.expect_op("(")?;
                    let _ = self.parse_quals()?;
                    let ty = self.parse_type(None)?.ty;
                    self.expect_op(")")?;
                    let (size, align) = msl_type_size_align(&ty, &self.structs)?;
                    return Ok(i64::from(if is_align { align } else { size }));
                }
                if let Some(&v) = self.enum_values.get(&name) {
                    self.pos += 1;
                    return Ok(v);
                }
                if let Some(g) = self.globals.iter().find(|g| g.name == name && g.is_const).cloned() {
                    if let Some(init) = g.init {
                        let v = self.eval_const_expr_i64(&init, 0)
                            .map_err(|e| format!("while evaluating constant `{name}`: {e}"))?;
                        self.pos += 1;
                        return Ok(v);
                    }
                }
                self.err(format!("expected constant integer expression, found identifier `{name}`"))
            }
            other => self.err(format!(
                "expected constant integer expression, found {}",
                tok_desc(&other)
            )),
        }
    }

    fn parse_type(&mut self, prefix_space: Option<u32>) -> Result<ParsedType, String> {
        if self.at_ident("metal") && self.at_op_n(1, "::") {
            self.pos += 2;
        }
        let base = self.parse_base_type()?;
        let mut ty = base;
        let mut is_ref = false;
        let mut space = prefix_space;
        if self.at_op("*") {
            self.pos += 1;
            if self.at_op("*") {
                return self.err("pointer-to-pointer types are not supported");
            }
            let sc = prefix_space.unwrap_or(STORAGE_FUNCTION);
            ty = Ty::Ptr(Box::new(ty), sc);
            space = Some(sc);
        } else if self.at_op("&") {
            self.pos += 1;
            let sc = prefix_space.ok_or_else(|| {
                "reference parameters require an address space (e.g. `constant T&`)".to_string()
            })?;
            ty = Ty::Ptr(Box::new(ty), sc);
            is_ref = true;
            space = Some(sc);
        }
        Ok(ParsedType { ty, is_ref, space })
    }

    fn parse_base_type(&mut self) -> Result<Ty, String> {
        let name = self.expect_ident()?;
        if name == "metal" && self.eat_op("::") {
            return self.parse_base_type();
        }
        if self.at_op("<") {
            // Built-in template types or template struct instantiation.
            if Self::is_template_type_name(&name) || self.template_structs.iter().any(|s| s.name == name) {
                return self.parse_template_type(&name);
            }
            // Could be an unknown template-id; try parse as template type for better error.
            return self.parse_template_type(&name);
        }
        if name == "sampler" {
            return Ok(Ty::Sampler);
        }
        if name.starts_with("texture") || name.starts_with("depth") {
            return self.err(format!("`{name}` requires template arguments, e.g. `texture2d<float>`"));
        }
        if let Some(t) = self.primitive_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.vector_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.matrix_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.template_param_map.get(&name) {
            return Ok(t.clone());
        }
        if let Some(&id) = self.struct_names.get(&name) {
            return Ok(Ty::Struct(id));
        }
        if let Some(t) = self.type_aliases.get(&name) {
            return Ok(t.clone());
        }
        Err(format!("unknown type `{name}`"))
    }

    fn primitive_type(&self, name: &str) -> Option<Ty> {
        let n = name.strip_prefix("packed_").unwrap_or(name);
        Some(match n {
            "void" => Ty::Void,
            "bool" => Ty::Bool,
            "float" | "half" | "double" | "float32_t" | "float16_t" | "float64_t" => Ty::Float(32),
            "int" | "int32_t" | "short" | "int16_t" | "char" | "int8_t" | "ptrdiff_t"
            | "intptr_t" => Ty::Int(32, true),
            "uint" | "uint32_t" | "ushort" | "uint16_t" | "uchar" | "uint8_t" | "size_t"
            | "uintptr_t" => Ty::Int(32, false),
            "long" | "int64_t" => Ty::Int(64, true),
            "ulong" | "uint64_t" => Ty::Int(64, false),
            "atomic_int" => Ty::Int(32, true),
            "atomic_uint" => Ty::Int(32, false),
            "atomic_long" | "atomic_int64_t" => Ty::Int(64, true),
            "atomic_ulong" | "atomic_uint64_t" => Ty::Int(64, false),
            _ => return None,
        })
    }

    fn vector_type(&self, name: &str) -> Option<Ty> {
        let packed = name.starts_with("packed_");
        let n = name.strip_prefix("packed_").unwrap_or(name);
        let (base, count) = split_vec_name(n)?;
        let elem = match base {
            "float" | "half" | "double" | "float32_t" => Ty::Float(32),
            "int" | "int32_t" | "short" | "char" => Ty::Int(32, true),
            "uint" | "uint32_t" | "ushort" | "uchar" => Ty::Int(32, false),
            "long" => Ty::Int(64, true),
            "ulong" => Ty::Int(64, false),
            "bool" => Ty::Bool,
            _ => return None,
        };
        Some(if packed {
            Ty::PackedVector(Box::new(elem), count)
        } else {
            Ty::Vector(Box::new(elem), count)
        })
    }

    fn matrix_type(&self, name: &str) -> Option<Ty> {
        let packed = name.starts_with("packed_");
        let n = name.strip_prefix("packed_").unwrap_or(name);
        let idx = n.find('x')?;
        let (lhs, rhs) = (&n[..idx], &n[idx + 1..]);
        if rhs.len() != 1 {
            return None;
        }
        let rows: u32 = rhs.parse().ok()?;
        if !(2..=4).contains(&rows) {
            return None;
        }
        if lhs.len() < 2 {
            return None;
        }
        let (base, cols_s) = lhs.split_at(lhs.len() - 1);
        let cols: u32 = cols_s.parse().ok()?;
        if !(2..=4).contains(&cols) {
            return None;
        }
        let elem = match base {
            "float" | "half" | "double" | "float32_t" => Ty::Float(32),
            _ => return None,
        };
        Some(if packed {
            Ty::PackedMatrix(Box::new(elem), cols, rows)
        } else {
            Ty::Matrix(Box::new(elem), cols, rows)
        })
    }

    fn parse_template_type(&mut self, name: &str) -> Result<Ty, String> {
        self.expect_op("<")?;
        match name {
            "vec" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let n = self.parse_const_u32()?;
                self.expect_op(">")?;
                if !(2..=4).contains(&n) {
                    return Err(format!("vector width {n} is not supported"));
                }
                Ok(Ty::Vector(Box::new(elem), n))
            }
            "array" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let n = self.parse_const_u32()?;
                self.expect_op(">")?;
                Ok(Ty::Array(Box::new(elem), n))
            }
            "matrix" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let cols = self.parse_const_u32()?;
                self.expect_op(",")?;
                let rows = self.parse_const_u32()?;
                self.expect_op(">")?;
                if !(2..=4).contains(&cols) || !(2..=4).contains(&rows) {
                    return Err(format!("matrix shape {cols}x{rows} is not supported"));
                }
                Ok(Ty::Matrix(Box::new(elem), cols, rows))
            }
            "atomic" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(">")?;
                match elem {
                    Ty::Int(32, _) | Ty::Int(64, _) => Ok(elem),
                    other => Err(format!(
                        "atomic<{other:?}> is not supported (only 32-bit and 64-bit integer atomics are supported)"
                    )),
                }
            }
            _ if name.starts_with("texture") || name.starts_with("depth") => {
                let (dim, arrayed, ms, depth, default_sampled) = match name {
                    "texture1d" => (0u32, false, false, 0u32, Ty::Float(32)),
                    "texture1d_array" => (0, true, false, 0, Ty::Float(32)),
                    "texture2d" => (1, false, false, 0, Ty::Float(32)),
                    "texture2d_array" => (1, true, false, 0, Ty::Float(32)),
                    "texture2d_ms" => (1, false, true, 0, Ty::Float(32)),
                    "texture2d_ms_array" => (1, true, true, 0, Ty::Float(32)),
                    "texture3d" => (2, false, false, 0, Ty::Float(32)),
                    "texturecube" => (3, false, false, 0, Ty::Float(32)),
                    "texturecube_array" => (3, true, false, 0, Ty::Float(32)),
                    "texture_buffer" => (5, false, false, 0, Ty::Float(32)),
                    "depth2d" => (1, false, false, 1, Ty::Float(32)),
                    "depth2d_array" => (1, true, false, 1, Ty::Float(32)),
                    "depth2d_ms" => (1, false, true, 1, Ty::Float(32)),
                    "depth2d_ms_array" => (1, true, true, 1, Ty::Float(32)),
                    "depthcube" => (3, false, false, 1, Ty::Float(32)),
                    "depthcube_array" => (3, true, false, 1, Ty::Float(32)),
                    _ => return Err(format!("unsupported texture type `{name}`")),
                };
                let elem = self.parse_type(None)?.ty;
                let mut sampled_flag = 1u32;
                if self.eat_op(",") {
                    let ns = self.expect_ident()?;
                    if ns != "access" {
                        return Err(format!("expected `access::...`, found `{ns}`"));
                    }
                    self.expect_op("::")?;
                    let kind = self.expect_ident()?;
                    sampled_flag = match kind.as_str() {
                        "sample" => 1,
                        "read" | "write" | "read_write" => 2,
                        other => return Err(format!("unsupported texture access `{other}`")),
                    };
                }
                self.expect_op(">")?;
                if !matches!(elem, Ty::Float(_) | Ty::Int(_, _)) {
                    return Err("texture sampled type must be float, half, int or uint".into());
                }
                let _ = default_sampled;
                Ok(Ty::Image(Box::new(ImageTy {
                    sampled: Box::new(elem),
                    dim,
                    arrayed,
                    ms,
                    sampled_flag,
                    format: 0,
                    depth,
                })))
            }
            _ => {
                // User-defined template struct instantiation.
                let args = self.parse_template_arg_list_after_lt()?;
                self.instantiate_template_struct(name, &args)
            }
        }
    }

    fn parse_template_arg_list_after_lt(&mut self) -> Result<Vec<TemplateArg>, String> {
        let mut args = Vec::new();
        if self.eat_op(">") {
            return Ok(args);
        }
        loop {
            // Try type first, then integer constant.
            let save = self.pos;
            if let Ok(ty) = self.parse_type(None) {
                // If this looks like a type arg, accept it.
                if self.at_op(",") || self.at_op(">") {
                    args.push(TemplateArg::Type(ty.ty));
                } else {
                    // Might be a non-type expr that started like an ident; backtrack.
                    self.pos = save;
                    let v = self.parse_const_i64_expr()?;
                    args.push(TemplateArg::Value(v));
                }
            } else {
                self.pos = save;
                let v = self.parse_const_i64_expr()?;
                args.push(TemplateArg::Value(v));
            }
            if self.eat_op(",") {
                if self.eat_op(">") {
                    break;
                }
                continue;
            }
            self.expect_op(">")?;
            break;
        }
        Ok(args)
    }

    fn parse_const_i64_expr(&mut self) -> Result<i64, String> {
        let e = self.parse_assign()?;
        self.eval_const_i64(&e)
    }

    fn eval_const_i64(&self, e: &Expr) -> Result<i64, String> {
        match e {
            Expr::IntLit(v, _) => Ok(*v as i64),
            Expr::BoolLit(b) => Ok(if *b { 1 } else { 0 }),
            Expr::Unary(UnOp::Neg, inner) => Ok(-self.eval_const_i64(inner)?),
            Expr::Unary(UnOp::BitNot, inner) => Ok(!self.eval_const_i64(inner)?),
            Expr::Unary(UnOp::Not, inner) => Ok(if self.eval_const_i64(inner)? == 0 { 1 } else { 0 }),
            Expr::Binary(op, a, b) => {
                let av = self.eval_const_i64(a)?;
                let bv = self.eval_const_i64(b)?;
                Ok(match op {
                    BinOp::Add => av.wrapping_add(bv),
                    BinOp::Sub => av.wrapping_sub(bv),
                    BinOp::Mul => av.wrapping_mul(bv),
                    BinOp::Div => if bv == 0 { 0 } else { av / bv },
                    BinOp::Mod => if bv == 0 { 0 } else { av % bv },
                    BinOp::Shl => av.wrapping_shl((bv as u32) & 63),
                    BinOp::Shr => av.wrapping_shr((bv as u32) & 63),
                    BinOp::BitAnd => av & bv,
                    BinOp::BitOr => av | bv,
                    BinOp::BitXor => av ^ bv,
                    BinOp::Eq => (av == bv) as i64,
                    BinOp::Ne => (av != bv) as i64,
                    BinOp::Lt => (av < bv) as i64,
                    BinOp::Le => (av <= bv) as i64,
                    BinOp::Gt => (av > bv) as i64,
                    BinOp::Ge => (av >= bv) as i64,
                    BinOp::And => ((av != 0) && (bv != 0)) as i64,
                    BinOp::Or => ((av != 0) || (bv != 0)) as i64,
                })
            }
            Expr::Ternary(c, t, f) => {
                if self.eval_const_i64(c)? != 0 { self.eval_const_i64(t) } else { self.eval_const_i64(f) }
            }
            Expr::Ident(name) => {
                if let Some(v) = self.enum_values.get(name) {
                    return Ok(*v);
                }
                Err(format!("non-constant template argument `{name}`"))
            }
            _ => Err("template argument must be a type or integer constant expression".into()),
        }
    }

    fn mangle_template_name(name: &str, args: &[TemplateArg]) -> String {
        let mut out = name.to_string();
        out.push_str("__");
        for (i, a) in args.iter().enumerate() {
            if i > 0 { out.push('_'); }
            match a {
                TemplateArg::Type(t) => out.push_str(&Self::mangle_ty(t)),
                TemplateArg::Value(v) => { out.push('v'); out.push_str(&v.to_string()); }
            }
        }
        out
    }

    fn mangle_ty(t: &Ty) -> String {
        match t {
            Ty::Void => "void".into(),
            Ty::Bool => "bool".into(),
            Ty::Int(w, s) => format!("{}{}", if *s { "i" } else { "u" }, w),
            Ty::Float(w) => format!("f{w}"),
            Ty::Vector(e, n) => format!("vec{}_{}", n, Self::mangle_ty(e)),
            Ty::PackedVector(e, n) => format!("pvec{}_{}", n, Self::mangle_ty(e)),
            Ty::Matrix(e, c, r) => format!("mat{}x{}_{}", c, r, Self::mangle_ty(e)),
            Ty::PackedMatrix(e, c, r) => format!("pmat{}x{}_{}", c, r, Self::mangle_ty(e)),
            Ty::Array(e, n) => format!("arr{}_{}", n, Self::mangle_ty(e)),
            Ty::BufArray(e, n, _) => format!("barr{}_{}", n, Self::mangle_ty(e)),
            Ty::RuntimeArray(e) => format!("rtarr_{}", Self::mangle_ty(e)),
            Ty::BufRuntimeArray(e, _) => format!("brtarr_{}", Self::mangle_ty(e)),
            Ty::Struct(id) => format!("s{id}"),
            Ty::Image(img) => format!("img{}_d{}_a{}_m{}", Self::mangle_ty(&img.sampled), img.dim, img.arrayed as u8, img.ms as u8),
            Ty::SampledImage(t) => format!("simg_{}", Self::mangle_ty(t)),
            Ty::Sampler => "sampler".into(),
            Ty::Ptr(e, sc) => format!("ptr{}_{}", sc, Self::mangle_ty(e)),
            Ty::Function(r, ps) => {
                let mut s = format!("fn_{}", Self::mangle_ty(r));
                for p in ps { s.push('_'); s.push_str(&Self::mangle_ty(p)); }
                s
            }
        }
    }

    fn substitute_ty(ty: &Ty, subs: &HashMap<u32, Ty>) -> Ty {
        match ty {
            Ty::Vector(e, n) => Ty::Vector(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::PackedVector(e, n) => Ty::PackedVector(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::Matrix(e, c, r) => Ty::Matrix(Box::new(Self::substitute_ty(e, subs)), *c, *r),
            Ty::PackedMatrix(e, c, r) => Ty::PackedMatrix(Box::new(Self::substitute_ty(e, subs)), *c, *r),
            Ty::Array(e, n) => Ty::Array(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::BufArray(e, n, s) => Ty::BufArray(Box::new(Self::substitute_ty(e, subs)), *n, *s),
            Ty::RuntimeArray(e) => Ty::RuntimeArray(Box::new(Self::substitute_ty(e, subs))),
            Ty::BufRuntimeArray(e, s) => Ty::BufRuntimeArray(Box::new(Self::substitute_ty(e, subs)), *s),
            Ty::Ptr(e, sc) => Ty::Ptr(Box::new(Self::substitute_ty(e, subs)), *sc),
            Ty::SampledImage(e) => Ty::SampledImage(Box::new(Self::substitute_ty(e, subs))),
            Ty::Image(img) => Ty::Image(Box::new(ImageTy {
                sampled: Box::new(Self::substitute_ty(&img.sampled, subs)),
                dim: img.dim,
                arrayed: img.arrayed,
                ms: img.ms,
                sampled_flag: img.sampled_flag,
                format: img.format,
                depth: img.depth,
            })),
            Ty::Struct(id) if (*id & 0xFFFF_0000) == 0xFFFF_0000 => {
                subs.get(id).cloned().unwrap_or_else(|| ty.clone())
            }
            Ty::Function(r, ps) => Ty::Function(
                Box::new(Self::substitute_ty(r, subs)),
                ps.iter().map(|p| Self::substitute_ty(p, subs)).collect(),
            ),
            _ => ty.clone(),
        }
    }

    fn instantiate_template_struct(&mut self, name: &str, args: &[TemplateArg]) -> Result<Ty, String> {
        let tmpl = self
            .template_structs
            .iter()
            .find(|s| s.name == name)
            .cloned()
            .ok_or_else(|| format!("unknown template type `{name}`"))?;
        if tmpl.params.len() != args.len() {
            return Err(format!(
                "template struct `{name}` expects {} argument(s), found {}",
                tmpl.params.len(),
                args.len()
            ));
        }
        let mangled = Self::mangle_template_name(name, args);
        if let Some(&id) = self.struct_names.get(&mangled) {
            return Ok(Ty::Struct(id));
        }
        // Reserve name to break recursion.
        let id = self.structs.len() as u32;
        self.struct_names.insert(mangled.clone(), id);
        self.structs.push(StructDef { name: mangled.clone(), fields: Vec::new() });

        let mut subs: HashMap<u32, Ty> = HashMap::new();
        let mut value_subs: HashMap<String, i64> = HashMap::new();
        for (i, (p, a)) in tmpl.params.iter().zip(args.iter()).enumerate() {
            match (p, a) {
                (TemplateParam::Type(_), TemplateArg::Type(t)) => {
                    subs.insert(0xFFFF_0000 + i as u32, t.clone());
                }
                (TemplateParam::Value(_, pname), TemplateArg::Value(v)) => {
                    value_subs.insert(pname.clone(), *v);
                }
                (TemplateParam::Type(_), TemplateArg::Value(_)) => {
                    return Err(format!("template struct `{name}` parameter {} expects a type", i + 1));
                }
                (TemplateParam::Value(_, _), TemplateArg::Type(_)) => {
                    return Err(format!("template struct `{name}` parameter {} expects a value", i + 1));
                }
            }
        }

        // Instantiate fields. We need to support non-type value params used in array sizes.
        // Do a simple field re-parse style substitution over Ty/array lengths by rebuilding.
        let mut fields = Vec::new();
        for f in &tmpl.fields {
            let mut ty = Self::substitute_ty(&f.ty, &subs);
            ty = self.substitute_array_values(&ty, &value_subs);
            fields.push(FieldDef {
                name: f.name.clone(),
                ty,
                attrs: f.attrs.clone(),
            });
        }
        self.structs[id as usize] = StructDef { name: mangled, fields };
        Ok(Ty::Struct(id))
    }

    fn substitute_array_values(&self, ty: &Ty, values: &HashMap<String, i64>) -> Ty {
        // Non-type template values are only used for array extents in this frontend.
        // The sentinel for an unresolved non-type array extent is encoded as Array(elem, u32::MAX - k)
        // by the template parser, with mapping stored in `template_value_sentinels`.
        // Fallback: if no sentinel was used, nothing to do.
        let _ = values;
        match ty {
            Ty::Vector(e, n) => Ty::Vector(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::PackedVector(e, n) => Ty::PackedVector(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::Matrix(e, c, r) => Ty::Matrix(Box::new(self.substitute_array_values(e, values)), *c, *r),
            Ty::PackedMatrix(e, c, r) => Ty::PackedMatrix(Box::new(self.substitute_array_values(e, values)), *c, *r),
            Ty::Array(e, n) => Ty::Array(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::BufArray(e, n, s) => Ty::BufArray(Box::new(self.substitute_array_values(e, values)), *n, *s),
            Ty::RuntimeArray(e) => Ty::RuntimeArray(Box::new(self.substitute_array_values(e, values))),
            Ty::BufRuntimeArray(e, s) => Ty::BufRuntimeArray(Box::new(self.substitute_array_values(e, values)), *s),
            Ty::Ptr(e, sc) => Ty::Ptr(Box::new(self.substitute_array_values(e, values)), *sc),
            Ty::Image(img) => Ty::Image(Box::new(ImageTy {
                sampled: Box::new(self.substitute_array_values(&img.sampled, values)),
                dim: img.dim, arrayed: img.arrayed, ms: img.ms,
                sampled_flag: img.sampled_flag, format: img.format, depth: img.depth,
            })),
            Ty::SampledImage(e) => Ty::SampledImage(Box::new(self.substitute_array_values(e, values))),
            _ => ty.clone(),
        }
    }

    fn parse_attrs(&mut self) -> Result<Vec<Attr>, String> {
        let mut out = Vec::new();
        while self.at_op("[") && self.at_op_n(1, "[") {
            self.pos += 2;
            if self.at_op("]") {
                // empty `[[]]` is not meaningful but tolerate
                self.pos += 1;
                self.expect_op("]")?;
                continue;
            }
            loop {
                // Tolerate namespaced attributes like clang::fallthrough by consuming a scoped name.
                let mut name = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => {
                        // Unknown attribute form; skip to closing ]]
                        while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                            self.pos += 1;
                        }
                        break;
                    }
                };
                while self.at_op("::") {
                    // consume ::ident to form scoped attribute name
                    let save = self.pos;
                    self.pos += 1;
                    match self.peek().clone() {
                        Tok::Ident(s) => { self.pos += 1; name.push_str("::"); name.push_str(&s); }
                        _ => { self.pos = save; break; }
                    }
                }
                let mut args = Vec::new();
                if self.eat_op("(") {
                    if !self.at_op(")") {
                        loop {
                            match self.peek().clone() {
                                Tok::Int(v, _) => {
                                    self.pos += 1;
                                    args.push(AttrArg::Num(u32::try_from(v).unwrap_or(u32::MAX)));
                                }
                                Tok::Ident(s) => {
                                    self.pos += 1;
                                    // allow scoped idents inside args (rare but harmless)
                                    let mut ident = s;
                                    while self.at_op("::") {
                                        let save = self.pos;
                                        self.pos += 1;
                                        if let Tok::Ident(s2) = self.peek().clone() {
                                            self.pos += 1;
                                            ident.push_str("::");
                                            ident.push_str(&s2);
                                        } else {
                                            self.pos = save;
                                            break;
                                        }
                                    }
                                    if let Some(rest) = ident.strip_prefix("locn") {
                                        if let Ok(n) = rest.parse::<u32>() {
                                            args.push(AttrArg::Num(n));
                                        } else {
                                            args.push(AttrArg::Ident(ident));
                                        }
                                    } else if let Ok(n) = ident.parse::<u32>() {
                                        args.push(AttrArg::Num(n));
                                    } else {
                                        args.push(AttrArg::Ident(ident));
                                    }
                                }
                                Tok::Op(")") => break,
                                _ => {
                                    // Unknown arg token; skip conservatively
                                    self.pos += 1;
                                }
                            }
                            if self.eat_op(")") {
                                break;
                            }
                            if self.eat_op(",") {
                                if self.at_op(")") { self.pos += 1; break; }
                                continue;
                            }
                            // Unexpected token in args - skip to ')'
                            while !self.at_op(")") && !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                                self.pos += 1;
                            }
                            if self.eat_op(")") { break; }
                            break;
                        }
                    } else {
                        self.pos += 1;
                    }
                }
                out.push(Attr { name, args });
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            // consume closing ]]
            while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                // Be tolerant: skip unexpected junk inside attribute block
                self.pos += 1;
            }
            self.expect_op("]")?;
            self.expect_op("]")?;
        }
        Ok(out)
    }

    fn parse_block(&mut self) -> Result<Stmt, String> {
        self.expect_op("{")?;
        let mut stmts = Vec::new();
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err("unterminated block (missing `}`)");
            }
            stmts.push(self.parse_stmt()?);
        }
        self.expect_op("}")?;
        Ok(Stmt::Block(stmts))
    }

    fn starts_decl(&mut self) -> bool {
        let save = self.pos;
        let ok = (|| -> bool {
            let Ok(q) = self.parse_quals() else {
                return false;
            };
            if q.stage.is_some() {
                return false;
            }
            if self.at_ident("auto") {
                return true;
            }
            if self.parse_type(q.space).is_err() {
                return false;
            }
            matches!(self.peek(), Tok::Ident(_))
        })();
        self.pos = save;
        ok
    }

    fn parse_decl(&mut self) -> Result<Stmt, String> {
        let q = self.parse_quals()?;
        if q.stage.is_some() {
            return self.err("stage qualifier is not valid inside a function");
        }
        if self.at_ident("auto") {
            self.pos += 1;
            let mut decls = Vec::new();
            loop {
                let name = self.expect_ident()?;
                if !self.eat_op("=") {
                    return self.err("`auto` declaration requires an initializer");
                }
                let init = self.parse_assign()?;
                decls.push(Stmt::DeclAuto(name, init));
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            self.expect_op(";")?;
            if decls.len() == 1 {
                return Ok(decls.pop().unwrap());
            }
            return Ok(Stmt::Block(decls));
        }
        let pty = self.parse_type(q.space)?;
        if pty.ty == Ty::Void {
            return self.err("variable cannot be declared with type void");
        }
        let mut decls = Vec::new();
        loop {
            let name = self.expect_ident()?;
            let mut ty = pty.ty.clone();
            let dims = self.parse_array_dims()?;
            for d in dims.into_iter().rev() {
                ty = Ty::Array(Box::new(ty), d);
            }
            let init = if self.eat_op("=") {
                Some(self.parse_assign()?)
            } else {
                None
            };
            decls.push(Stmt::Decl(ty, name, init));
            if self.eat_op(",") {
                continue;
            }
            break;
        }
        self.expect_op(";")?;
        if decls.len() == 1 {
            Ok(decls.pop().unwrap())
        } else {
            Ok(Stmt::Block(decls))
        }
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        // Skip statement-level attributes like [[clang::fallthrough]];
        if self.at_op("[") && self.at_op_n(1, "[") {
            let _ = self.parse_attrs()?;
            // fallthrough attribute may be followed by ';' or by the next statement/case label
            if self.eat_op(";") {
                return Ok(Stmt::Empty);
            }
            // continue parsing the actual statement
        }
        if self.at_op("{") {
            return self.parse_block();
        }
        if self.eat_op(";") {
            return Ok(Stmt::Empty);
        }
        if self.at_ident("static_assert") {
            self.parse_static_assert()?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("enum") {
            self.parse_enum()?;
            return Ok(Stmt::Empty);
        }
        if self.eat_ident_kw("discard") {
            self.expect_op(";")?;
            return Ok(Stmt::Discard);
        }
        if self.at_ident("using") {
            // local using alias: using X = Y;
            let save = self.pos;
            self.pos += 1;
            if let Tok::Ident(alias) = self.peek().clone() {
                self.pos += 1;
                if self.eat_op("=") {
                    let pty = self.parse_type(None)?;
                    let mut ty = pty.ty;
                    let dims = self.parse_array_dims()?;
                    for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                    self.expect_op(";")?;
                    self.type_aliases.insert(alias, ty);
                    return Ok(Stmt::Empty);
                }
            }
            // unknown using form - skip to semicolon
            self.pos = save + 1;
            while !self.at_op(";") && !matches!(self.peek(), Tok::Eof) { self.pos += 1; }
            self.expect_op(";")?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("if") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let then = Box::new(self.parse_stmt()?);
            let els = if self.eat_ident_kw("else") {
                Some(Box::new(self.parse_stmt()?))
            } else {
                None
            };
            return Ok(Stmt::If(cond, then, els));
        }
        if self.at_ident("for") {
            self.pos += 1;
            self.expect_op("(")?;
            let init = if self.eat_op(";") {
                None
            } else if self.starts_decl() {
                Some(Box::new(self.parse_decl()?))
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(Box::new(Stmt::Expr(e)))
            };
            let cond = if self.eat_op(";") {
                None
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(e)
            };
            let step = if self.eat_op(")") {
                None
            } else {
                let e = self.parse_expr()?;
                self.expect_op(")")?;
                Some(e)
            };
            let body = Box::new(self.parse_stmt()?);
            return Ok(Stmt::For(init, cond, step, body));
        }
        if self.at_ident("while") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let body = Box::new(self.parse_stmt()?);
            return Ok(Stmt::While(cond, body));
        }
        if self.at_ident("do") {
            self.pos += 1;
            let body = Box::new(self.parse_stmt()?);
            if !self.eat_ident_kw("while") {
                return self.err("expected `while` after `do` body");
            }
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op(";")?;
            return Ok(Stmt::DoWhile(body, cond));
        }
        if self.eat_ident_kw("break") {
            self.expect_op(";")?;
            return Ok(Stmt::Break);
        }
        if self.eat_ident_kw("continue") {
            self.expect_op(";")?;
            return Ok(Stmt::Continue);
        }
        if self.eat_ident_kw("return") {
            if self.eat_op(";") {
                return Ok(Stmt::Return(None));
            }
            let e = self.parse_expr()?;
            self.expect_op(";")?;
            return Ok(Stmt::Return(Some(e)));
        }
        if self.at_ident("switch") {
            self.pos += 1;
            self.expect_op("(")?;
            let sel = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op("{")?;
            let mut cases: Vec<SwitchCase> = Vec::new();
            while !self.eat_op("}") {
                if self.eat_ident_kw("case") {
                    let mut values = Vec::new();
                    loop {
                        values.push(self.parse_expr()?);
                        self.expect_op(":")?;
                        if !self.eat_ident_kw("case") {
                            break;
                        }
                    }
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values, body });
                } else if self.eat_ident_kw("default") {
                    self.expect_op(":")?;
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values: Vec::new(), body });
                } else {
                    return self.err("expected `case`, `default`, or `}` in switch");
                }
            }
            return Ok(Stmt::Switch(sel, cases));
        }
        if self.starts_decl() {
            return self.parse_decl();
        }
        let e = self.parse_expr()?;
        self.expect_op(";")?;
        Ok(Stmt::Expr(e))
    }

    fn parse_expr(&mut self) -> Result<Expr, String> {
        self.parse_assign()
    }

    fn parse_assign(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_ternary()?;
        let op = match self.peek() {
            Tok::Op("=") => Some(AssignOp::Assign),
            Tok::Op("+=") => Some(AssignOp::Add),
            Tok::Op("-=") => Some(AssignOp::Sub),
            Tok::Op("*=") => Some(AssignOp::Mul),
            Tok::Op("/=") => Some(AssignOp::Div),
            Tok::Op("%=") => Some(AssignOp::Mod),
            Tok::Op("&=") => Some(AssignOp::And),
            Tok::Op("|=") => Some(AssignOp::Or),
            Tok::Op("^=") => Some(AssignOp::Xor),
            Tok::Op("<<=") => Some(AssignOp::Shl),
            Tok::Op(">>=") => Some(AssignOp::Shr),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let rhs = self.parse_assign()?;
            return Ok(Expr::Assign(op, Box::new(lhs), Box::new(rhs)));
        }
        Ok(lhs)
    }

    fn parse_ternary(&mut self) -> Result<Expr, String> {
        let cond = self.parse_bin(0)?;
        if self.eat_op("?") {
            let a = self.parse_assign()?;
            self.expect_op(":")?;
            let b = self.parse_assign()?;
            return Ok(Expr::Ternary(Box::new(cond), Box::new(a), Box::new(b)));
        }
        Ok(cond)
    }

    fn parse_bin(&mut self, level: usize) -> Result<Expr, String> {
        if level >= 10 {
            return self.parse_unary();
        }
        let mut lhs = self.parse_bin(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => BinOp::Or,
                (1, Tok::Op("&&")) => BinOp::And,
                (2, Tok::Op("|")) => BinOp::BitOr,
                (3, Tok::Op("^")) => BinOp::BitXor,
                (4, Tok::Op("&")) => BinOp::BitAnd,
                (5, Tok::Op("==")) => BinOp::Eq,
                (5, Tok::Op("!=")) => BinOp::Ne,
                (6, Tok::Op("<")) => BinOp::Lt,
                (6, Tok::Op("<=")) => BinOp::Le,
                (6, Tok::Op(">")) => BinOp::Gt,
                (6, Tok::Op(">=")) => BinOp::Ge,
                (7, Tok::Op("<<")) => BinOp::Shl,
                (7, Tok::Op(">>")) => BinOp::Shr,
                (8, Tok::Op("+")) => BinOp::Add,
                (8, Tok::Op("-")) => BinOp::Sub,
                (9, Tok::Op("*")) => BinOp::Mul,
                (9, Tok::Op("/")) => BinOp::Div,
                (9, Tok::Op("%")) => BinOp::Mod,
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_bin(level + 1)?;
            lhs = Expr::Binary(op, Box::new(lhs), Box::new(rhs));
        }
        Ok(lhs)
    }

    fn parse_unary(&mut self) -> Result<Expr, String> {
        let op = match self.peek() {
            Tok::Op("-") => Some(UnOp::Neg),
            Tok::Op("+") => Some(UnOp::Plus),
            Tok::Op("!") => Some(UnOp::Not),
            Tok::Op("~") => Some(UnOp::BitNot),
            Tok::Op("++") => Some(UnOp::PreInc),
            Tok::Op("--") => Some(UnOp::PreDec),
            Tok::Op("*") => Some(UnOp::Deref),
            Tok::Op("&") => Some(UnOp::AddrOf),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let e = self.parse_unary()?;
            return Ok(Expr::Unary(op, Box::new(e)));
        }
        self.parse_postfix()
    }

    fn parse_postfix(&mut self) -> Result<Expr, String> {
        let mut e = self.parse_primary()?;
        loop {
            if self.eat_op("(") {
                let args = self.parse_call_args(")")?;
                e = Expr::Call(Box::new(e), args);
            } else if self.eat_op("[") {
                let idx = self.parse_expr()?;
                self.expect_op("]")?;
                e = Expr::Index(Box::new(e), Box::new(idx));
            } else if self.eat_op(".") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, false);
            } else if self.eat_op("->") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, true);
            } else if self.eat_op("++") {
                e = Expr::Unary(UnOp::PostInc, Box::new(e));
            } else if self.eat_op("--") {
                e = Expr::Unary(UnOp::PostDec, Box::new(e));
            } else {
                break;
            }
        }
        Ok(e)
    }

    fn parse_call_args(&mut self, close: &str) -> Result<Vec<Expr>, String> {
        let mut args = Vec::new();
        if self.eat_op(close) {
            return Ok(args);
        }
        loop {
            args.push(self.parse_assign()?);
            if self.eat_op(close) {
                break;
            }
            self.expect_op(",")?;
        }
        Ok(args)
    }

    fn parse_primary(&mut self) -> Result<Expr, String> {
        match self.peek().clone() {
            Tok::Int(v, s) => {
                self.pos += 1;
                Ok(Expr::IntLit(v, s))
            }
            Tok::Float(v, s) => {
                self.pos += 1;
                Ok(Expr::FloatLit(v, s))
            }
            Tok::Op("(") => {
                // C-style cast: (type) unary-expr
                let save = self.pos;
                self.pos += 1; // '('
                if let Ok(pty) = self.parse_type(None) {
                    if self.at_op(")") {
                        // Lookahead: only treat as cast if next token can start an expression/cast target.
                        let after = self.pos + 1;
                        let can_cast = matches!(
                            self.toks.get(after).map(|(t, _)| t),
                            Some(Tok::Ident(_))
                                | Some(Tok::Int(_, _))
                                | Some(Tok::Float(_, _))
                                | Some(Tok::Op("("))
                                | Some(Tok::Op("-"))
                                | Some(Tok::Op("+"))
                                | Some(Tok::Op("!"))
                                | Some(Tok::Op("~"))
                                | Some(Tok::Op("*"))
                                | Some(Tok::Op("&"))
                                | Some(Tok::Op("++"))
                                | Some(Tok::Op("--"))
                        );
                        // Avoid mis-parsing `(name)` where name is both type and var? Rare in MSL; prefer cast only for obvious cases.
                        let is_plain_type = matches!(pty.ty, Ty::Void|Ty::Bool|Ty::Int(_,_)|Ty::Float(_)|Ty::Vector(_,_)|Ty::PackedVector(_,_)|Ty::Matrix(_,_,_)|Ty::PackedMatrix(_,_,_)|Ty::Array(_,_)|Ty::Struct(_)|Ty::Image(_)|Ty::Sampler|Ty::Ptr(_,_)|Ty::BufArray(_,_,_)|Ty::RuntimeArray(_)|Ty::BufRuntimeArray(_,_)|Ty::SampledImage(_));
                        if can_cast && is_plain_type {
                            self.pos += 1; // ')'
                            let e = self.parse_unary()?;
                            return Ok(Expr::Cast(pty.ty, Box::new(e), CastKind::Convert));
                        }
                    }
                }
                // Not a cast; parse as parenthesized expression.
                self.pos = save;
                self.pos += 1;
                let e = self.parse_expr()?;
                self.expect_op(")")?;
                Ok(e)
            }
            Tok::Op("{") => {
                self.pos += 1;
                let mut items = Vec::new();
                if !self.at_op("}") {
                    loop {
                        items.push(self.parse_assign()?);
                        if !self.eat_op(",") {
                            break;
                        }
                        if self.at_op("}") {
                            break;
                        }
                    }
                }
                self.expect_op("}")?;
                Ok(Expr::InitList(items))
            }
            Tok::Ident(name) => {
                self.pos += 1;
                self.parse_ident_expr(name)
            }
            _ => self.err("unexpected token in expression"),
        }
    }

    fn is_template_type_name(name: &str) -> bool {
        matches!(name, "vec" | "array" | "matrix" | "atomic")
            || name.starts_with("texture")
            || name.starts_with("depth")
    }

    fn looks_like_ctor_name(&self, name: &str) -> bool {
        if Self::is_template_type_name(name) {
            return self.at_op("<");
        }
        if name == "sampler" {
            return false;
        }
        self.primitive_type(name).is_some()
            || self.vector_type(name).is_some()
            || self.matrix_type(name).is_some()
            || self.struct_names.contains_key(name)
            || self.type_aliases.contains_key(name)
    }

    fn parse_ident_expr(&mut self, name: String) -> Result<Expr, String> {
        if name == "true" {
            return Ok(Expr::BoolLit(true));
        }
        if name == "false" {
            return Ok(Expr::BoolLit(false));
        }
        if name == "sizeof" || name == "alignof" {
            let is_align = name == "alignof";
            self.expect_op("(")?;
            let _ = self.parse_quals()?;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(")")?;
            let (size, align) = msl_type_size_align(&ty, &self.structs)?;
            return Ok(const_int_expr(i64::from(if is_align { align } else { size })));
        }
        if let Some(&v) = self.enum_values.get(&name) {
            return Ok(const_int_expr(v));
        }
        if let Some(v) = memory_order_value(&name) {
            return Ok(const_int_expr(v));
        }
        if name == "metal" && self.eat_op("::") {
            let next = self.expect_ident()?;
            return self.parse_ident_expr(next);
        }
        // Generic scoped identifier: fast::sin, mem_flags::mem_threadgroup, simd_sum etc.
        if self.at_op("::") && name != "as_type" && name != "static_cast" && name != "reinterpret_cast" {
            // Peek ahead: if it looks like Type::member-or-enum-value (not a template type cast handled above)
            // consume the chain into a single scoped name.
            let mut scoped = name.clone();
            let save = self.pos;
            while self.eat_op("::") {
                let next = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => { self.pos = save; return Ok(Expr::Ident(name)); }
                };
                scoped.push_str("::");
                scoped.push_str(&next);
                // If this becomes a known cast-like pattern, bail out (handled by callers).
                if (scoped.ends_with("as_type") || scoped.ends_with("static_cast") || scoped.ends_with("reinterpret_cast")) && self.at_op("<") {
                    // let caller logic handle? too late; just keep scoped
                }
            }
            // Map common scoped constants
            match scoped.as_str() {
                "mem_flags::mem_none" => return Ok(Expr::IntLit(0, None)),
                "mem_flags::mem_threadgroup" => return Ok(Expr::IntLit(1, None)),
                "mem_flags::mem_device" => return Ok(Expr::IntLit(2, None)),
                "mem_flags::mem_texture" => return Ok(Expr::IntLit(4, None)),
                "mem_flags::mem_threadgroup_imageblock" => return Ok(Expr::IntLit(8, None)),
                "component::x" => return Ok(Expr::IntLit(0, None)),
                "component::y" => return Ok(Expr::IntLit(1, None)),
                "component::z" => return Ok(Expr::IntLit(2, None)),
                "component::w" => return Ok(Expr::IntLit(3, None)),
                _ => {}
            }
            if let Some(&v) = self.enum_values.get(&scoped) {
                return Ok(const_int_expr(v));
            }
            if let Some(v) = memory_order_value(&scoped) {
                return Ok(const_int_expr(v));
            }
            // Strip fast::/precise:: namespace for function names
            if let Some(rest) = scoped.strip_prefix("fast::") {
                return self.parse_ident_expr(rest.to_string());
            }
            if let Some(rest) = scoped.strip_prefix("precise::") {
                return self.parse_ident_expr(rest.to_string());
            }
            // If it ended up as just an identifier-like scoped name, treat as ident (may be function)
            return Ok(Expr::Ident(scoped));
        }
        if name == "as_type" && self.at_op("<") {
            self.pos += 1;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            return Ok(Expr::Cast(ty, Box::new(e), CastKind::Bitcast));
        }
        if (name == "static_cast" || name == "reinterpret_cast") && self.at_op("<") {
            self.pos += 1;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            let kind = if name == "reinterpret_cast" {
                CastKind::Bitcast
            } else {
                CastKind::Convert
            };
            return Ok(Expr::Cast(ty, Box::new(e), kind));
        }
        if self.looks_like_ctor_name(&name) && (self.at_op("(") || self.at_op("<")) {
            let save = self.pos;
            let ty_res = if name == "metal" {
                Err("metal".to_string())
            } else {
                let ty = if self.at_op("<") {
                    self.parse_template_type(&name)
                } else {
                    self.parse_known_type(&name)
                };
                ty
            };
            match ty_res {
                Ok(ty) if self.at_op("(") => {
                    self.pos += 1;
                    let args = self.parse_call_args(")")?;
                    return Ok(Expr::Construct(ty, args));
                }
                _ => {
                    self.pos = save;
                }
            }
        }
        Ok(Expr::Ident(name))
    }

    fn parse_known_type(&self, name: &str) -> Result<Ty, String> {
        if let Some(t) = self.primitive_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.vector_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.matrix_type(name) {
            return Ok(t);
        }
        if let Some(&id) = self.struct_names.get(name) {
            return Ok(Ty::Struct(id));
        }
        if let Some(t) = self.type_aliases.get(name) {
            return Ok(t.clone());
        }
        Err(format!("`{name}` is not a known type"))
    }
}

fn const_int_expr(v: i64) -> Expr {
    if v < 0 {
        Expr::Unary(UnOp::Neg, Box::new(Expr::IntLit(v.unsigned_abs(), None)))
    } else {
        Expr::IntLit(v as u64, None)
    }
}

fn memory_order_value(name: &str) -> Option<i64> {
    let short = name.rsplit("::").next().unwrap_or(name);
    let short = short.strip_prefix("memory_order_").unwrap_or(short);
    Some(match short {
        "relaxed" => 0,
        "consume" => 1,
        "acquire" => 2,
        "release" => 3,
        "acq_rel" => 4,
        "seq_cst" => 5,
        _ => return None,
    })
}

/// Natural (non-buffer) size/alignment used by `sizeof` and `alignof`.
fn msl_type_size_align(ty: &Ty, structs: &[StructDef]) -> Result<(u32, u32), String> {
    fn rec(ty: &Ty, structs: &[StructDef], depth: u32) -> Result<(u32, u32), String> {
        if depth > 32 {
            return Err("recursive type in sizeof/alignof".into());
        }
        match ty {
            Ty::Bool => Ok((1, 1)),
            Ty::Int(w, _) | Ty::Float(w) => {
                let b = (*w / 8).max(1);
                Ok((b, b))
            }
            Ty::Vector(elem, n) => {
                let (es, _) = rec(elem, structs, depth + 1)?;
                if *n == 2 {
                    Ok((es * 2, es * 2))
                } else {
                    Ok((es * 4, es * 4))
                }
            }
            Ty::PackedVector(elem, n) => {
                let (es, ea) = rec(elem, structs, depth + 1)?;
                let size = es.checked_mul(*n).ok_or("size overflow")?;
                // Packed vectors use the element alignment (no padding).
                Ok((size, ea))
            }
            Ty::Matrix(elem, cols, rows) => {
                let col = Ty::Vector(elem.clone(), *rows);
                let (cs, ca) = rec(&col, structs, depth + 1)?;
                let stride = round_up(cs, ca);
                Ok((cols.checked_mul(stride).ok_or("size overflow")?, ca))
            }
            Ty::PackedMatrix(elem, cols, rows) => {
                let col = Ty::PackedVector(elem.clone(), *rows);
                let (cs, ca) = rec(&col, structs, depth + 1)?;
                let stride = round_up(cs, ca.max(1));
                Ok((cols.checked_mul(stride).ok_or("size overflow")?, ca.max(1)))
            }
            Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                let (es, ea) = rec(elem, structs, depth + 1)?;
                let stride = round_up(es, ea);
                Ok((n.checked_mul(stride).ok_or("size overflow")?, ea))
            }
            Ty::Struct(sid) => {
                let def = structs
                    .get(*sid as usize)
                    .ok_or_else(|| "internal: bad struct id".to_string())?;
                let mut offset = 0u32;
                let mut max_align = 1u32;
                for f in &def.fields {
                    let (fs, fa) = rec(&f.ty, structs, depth + 1)?;
                    offset = round_up(offset, fa);
                    offset = offset.checked_add(fs).ok_or("struct size overflow")?;
                    max_align = max_align.max(fa);
                }
                Ok((round_up(offset, max_align), max_align))
            }
            other => Err(format!("sizeof/alignof is not available for {other:?}")),
        }
    }
    rec(ty, structs, 0)
}

fn split_vec_name(name: &str) -> Option<(&str, u32)> {
    let bytes = name.as_bytes();
    if bytes.is_empty() {
        return None;
    }
    let last = *bytes.last().unwrap() as char;
    let n: u32 = match last {
        '2' => 2,
        '3' => 3,
        '4' => 4,
        _ => return None,
    };
    let base = &name[..name.len() - 1];
    if base.is_empty() {
        return None;
    }
    Some((base, n))
}

// ---------------------------------------------------------------------------
// SPIR-V constants / helpers
// ---------------------------------------------------------------------------

