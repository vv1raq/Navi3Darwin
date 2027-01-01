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
            if self.at_ident("struct") || self.at_ident("class") {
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
        // Registered up front so member functions can name their own type.
        let id = self.structs.len() as u32;
        self.structs.push(StructDef { name: name.clone(), fields: Vec::new() });
        self.struct_names.insert(name.clone(), id);
        let mut fields = Vec::new();
        while !self.at_op("}") {
            if self.eat_ident_kw("public") || self.eat_ident_kw("private") || self.eat_ident_kw("protected") {
                self.expect_op(":")?;
                continue;
            }
            if matches!(self.peek(), Tok::Eof) {
                return self.err(format!("unterminated struct `{name}` (missing `}}`)"));
            }
            let q = self.parse_quals()?;
            if q.stage.is_some() {
                return self.err("stage qualifier is not valid on a struct field");
            }
            let pty = self.parse_type(q.space)?;
            let fname = self.expect_ident()?;
            if self.at_op("(") {
                self.parse_function(q, pty, format!("{name}::{fname}"))?;
                if let Some(f) = self.funcs.last_mut() {
                    f.params.insert(0, Param {
                        name: "this".into(),
                        ty: Ty::Ptr(Box::new(Ty::Struct(id)), STORAGE_FUNCTION),
                        is_ref: true,
                        space: Some(STORAGE_FUNCTION),
                        attrs: Vec::new(),
                    });
                }
                let _ = self.eat_op(";");
                continue;
            }
            if pty.ty == Ty::Void {
                return self.err(format!("struct `{name}` field cannot have type void"));
            }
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
        self.structs[id as usize].fields = fields;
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
        let const_method = self.eat_ident_kw("const");
        let mut attrs = self.parse_attrs()?;
        if const_method {
            attrs.push(Attr { name: "const_method".into(), args: Vec::new() });
        }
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

}
